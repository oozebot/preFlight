///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Lukáš Hejl @hejllukas, Tomáš Mészáros @tamasmeszaros, Oleksandra Iushchenko @YuSanka, Pavel Mikuš @Godrak, David Kocík @kocikdav, Enrico Turri @enricoturri1966, Filip Sykala @Jony01, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2023 Pedro Lamas @PedroLamas
///|/ Copyright (c) 2023 Mimoja @Mimoja
///|/ Copyright (c) 2020 - 2021 Sergey Kovalev @RandoMan70
///|/ Copyright (c) 2021 Niall Sheridan @nsheridan
///|/ Copyright (c) 2021 Martin Budden
///|/ Copyright (c) 2021 Ilya @xorza
///|/ Copyright (c) 2020 Paul Arden @ardenpm
///|/ Copyright (c) 2020 rongith
///|/ Copyright (c) 2019 Spencer Owen @spuder
///|/ Copyright (c) 2019 Stephan Reichhelm @stephanr
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/ Copyright (c) SuperSlicer 2018 Remi Durand @supermerill
///|/ Copyright (c) 2016 - 2017 Joseph Lenox @lordofhyphens
///|/ Copyright (c) Slic3r 2013 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2016 Vanessa Ezekowitz @VanessaE
///|/ Copyright (c) 2015 Alexander Rössler @machinekoder
///|/ Copyright (c) 2014 Petr Ledvina @ledvinap
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "PrintConfig.hpp"
#include "luminary/config/catalog/MachineLimits.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <boost/algorithm/string/replace.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/format.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/log/trivial.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/lexical_cast/bad_lexical_cast.hpp>
#include <boost/preprocessor/cat.hpp>
#include <cereal/cereal.hpp>
#include <set>
#include <map>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string_view>

#include "luminary/config/model/Config.hpp"
#include "luminary/core/I18N.hpp"
#include "luminary/core/format.hpp"
#include "luminary/config/thumbnails/Thumbnails.hpp"
#include "luminary/config/bed_types/BedTypes.hpp"
#include "luminary/config/nozzles/Nozzles.hpp"
#include "luminary/config/nozzles/TunedNozzles.hpp"
#include "luminary/core/enum_bitmask.hpp"
#include "luminary/core/Prelude.hpp"

namespace Luminary
{

static t_config_enum_names enum_names_from_keys_map(const t_config_enum_values &enum_keys_map)
{
    t_config_enum_names names;
    int cnt = 0;
    for (const auto &kvp : enum_keys_map)
        cnt = std::max(cnt, kvp.second);
    cnt += 1;
    names.assign(cnt, "");
    for (const auto &kvp : enum_keys_map)
        // Only assign if slot is empty, so first alphabetical name wins (e.g., "athena" over "classic")
        if (names[kvp.second].empty())
            names[kvp.second] = kvp.first;
    return names;
}

#define CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(NAME)                                               \
    static t_config_enum_names s_keys_names_##NAME = enum_names_from_keys_map(s_keys_map_##NAME); \
    template<>                                                                                    \
    const t_config_enum_values &ConfigOptionEnum<NAME>::get_enum_values()                         \
    {                                                                                             \
        return s_keys_map_##NAME;                                                                 \
    }                                                                                             \
    template<>                                                                                    \
    const t_config_enum_names &ConfigOptionEnum<NAME>::get_enum_names()                           \
    {                                                                                             \
        return s_keys_names_##NAME;                                                               \
    }

static t_config_enum_values s_keys_map_PrinterTechnology{{"FFF", ptFFF}, {"SLA", ptSLA}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrinterTechnology)

static const t_config_enum_values s_keys_map_GCodeFlavor{
    {"rapid", gcfRapid},           {"reprapfirmware", gcfRepRapFirmware},
    {"reprap", gcfRepRapSprinter}, {"repetier", gcfRepetier},
    {"teacup", gcfTeacup},         {"makerware", gcfMakerWare},
    {"marlin", gcfMarlinLegacy},   {"marlin2", gcfMarlinFirmware},
    {"klipper", gcfKlipper},       {"sailfish", gcfSailfish},
    {"smoothie", gcfSmoothie},     {"mach3", gcfMach3},
    {"machinekit", gcfMachinekit}, {"no-extrusion", gcfNoExtrusion}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(GCodeFlavor)

static const t_config_enum_values s_keys_map_MachineLimitsUsage{{"emit_to_gcode", int(MachineLimitsUsage::EmitToGCode)},
                                                                {"time_estimate_only",
                                                                 int(MachineLimitsUsage::TimeEstimateOnly)},
                                                                {"ignore", int(MachineLimitsUsage::Ignore)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(MachineLimitsUsage)

static const t_config_enum_values s_keys_map_PrintHostType{
    {"rapid", htRapid},         {"duet", htDuet},           {"moonraker", htMoonraker},
    {"prusalink", htPrusaLink}, {"octoprint", htOctoPrint}, {"flashair", htFlashAir},
    {"astrobox", htAstroBox},   {"repetier", htRepetier},   {"mks", htMKS},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrintHostType)

static const t_config_enum_values s_keys_map_AuthorizationType{{"key", atKeyPassword}, {"user", atUserPassword}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(AuthorizationType)

static const t_config_enum_values s_keys_map_FuzzySkinType{
    {"none", int(FuzzySkinType::None)},
    // No holes options
    {"external", int(FuzzySkinType::External)},
    {"external_plus1", int(FuzzySkinType::ExternalPlus1)},
    {"external_plus2", int(FuzzySkinType::ExternalPlus2)},
    {"external_plus3", int(FuzzySkinType::ExternalPlus3)},
    {"all", int(FuzzySkinType::All)},
    // With holes options
    {"external_with_holes", int(FuzzySkinType::ExternalWithHoles)},
    {"external_plus1_holes", int(FuzzySkinType::ExternalPlus1WithHoles)},
    {"external_plus2_holes", int(FuzzySkinType::ExternalPlus2WithHoles)},
    {"external_plus3_holes", int(FuzzySkinType::ExternalPlus3WithHoles)},
    {"allwalls", int(FuzzySkinType::AllWalls)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinType)

static const t_config_enum_values s_keys_map_FuzzySkinNoiseType{{"classic", int(FuzzySkinNoiseType::Classic)},
                                                                {"perlin", int(FuzzySkinNoiseType::Perlin)},
                                                                {"billow", int(FuzzySkinNoiseType::Billow)},
                                                                {"ridgedmulti", int(FuzzySkinNoiseType::RidgedMulti)},
                                                                {"voronoi", int(FuzzySkinNoiseType::Voronoi)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinNoiseType)

static const t_config_enum_values s_keys_map_FuzzySkinMode{{"displacement", int(FuzzySkinMode::Displacement)},
                                                           {"extrusion", int(FuzzySkinMode::Extrusion)},
                                                           {"combined", int(FuzzySkinMode::Combined)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinMode)

static const t_config_enum_values s_keys_map_FuzzySkinPointPlacement{{"standard",
                                                                      int(FuzzySkinPointPlacement::Standard)},
                                                                     {"shapefollowing",
                                                                      int(FuzzySkinPointPlacement::ShapeFollowing)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinPointPlacement)

static const t_config_enum_values s_keys_map_FuzzySkinPaintedPerimeters{
    {"external", int(FuzzySkinPaintedPerimeters::External)},
    {"external+1", int(FuzzySkinPaintedPerimeters::ExternalPlus1)},
    {"external+2", int(FuzzySkinPaintedPerimeters::ExternalPlus2)},
    {"external+3", int(FuzzySkinPaintedPerimeters::ExternalPlus3)},
    {"all", int(FuzzySkinPaintedPerimeters::All)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinPaintedPerimeters)

static const t_config_enum_values s_keys_map_FuzzySkinVisibilityDetection{
    {"precise", int(FuzzySkinVisibilityDetection::fsvdPrecise)},
    {"standard", int(FuzzySkinVisibilityDetection::fsvdStandard)},
    {"relaxed", int(FuzzySkinVisibilityDetection::fsvdRelaxed)},
    {"minimal", int(FuzzySkinVisibilityDetection::fsvdMinimal)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinVisibilityDetection)

static const t_config_enum_values s_keys_map_TopSurfaceVisibilityDetection{
    {"precise", int(TopSurfaceVisibilityDetection::tsvdPrecise)},
    {"standard", int(TopSurfaceVisibilityDetection::tsvdStandard)},
    {"relaxed", int(TopSurfaceVisibilityDetection::tsvdRelaxed)},
    {"minimal", int(TopSurfaceVisibilityDetection::tsvdMinimal)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(TopSurfaceVisibilityDetection)

static const t_config_enum_values s_keys_map_PerimeterCompression{{"off", int(pcMinimal)},
                                                                  {"minimal", int(pcMinimal)},
                                                                  {"moderate", int(pcModerate)},
                                                                  {"aggressive", int(pcAggressive)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PerimeterCompression)

static const t_config_enum_values s_keys_map_ThinWallPrecision{
    {"0.001", int(twp001)}, {"0.005", int(twp005)}, {"0.01", int(twp01)}, {"0.05", int(twp05)}, {"0.1", int(twp1)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ThinWallPrecision)

static const t_config_enum_values s_keys_map_FanSpinupResponseType{{"axial", int(FanSpinupResponseType::fsrtAxial)},
                                                                   {"blower", int(FanSpinupResponseType::fsrtBlower)},
                                                                   {"high_inertia",
                                                                    int(FanSpinupResponseType::fsrtHighInertia)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FanSpinupResponseType)

static const t_config_enum_values s_keys_map_InfillPattern{{"rectilinear", ipRectilinear},
                                                           {"monotonic", ipMonotonic},
                                                           {"monotoniclines", ipMonotonicLines},
                                                           {"alignedrectilinear", ipAlignedRectilinear},
                                                           {"alignedmonotonic", ipAlignedMonotonic},
                                                           {"grid", ipGrid},
                                                           {"triangles", ipTriangles},
                                                           {"stars", ipStars},
                                                           {"cubic", ipCubic},
                                                           {"line", ipLine},
                                                           {"concentric", ipConcentric},
                                                           {"honeycomb", ipHoneycomb},
                                                           {"3dhoneycomb", ip3DHoneycomb},
                                                           {"gyroid", ipGyroid},
                                                           {"hilbertcurve", ipHilbertCurve},
                                                           {"archimedeanchords", ipArchimedeanChords},
                                                           {"octagramspiral", ipOctagramSpiral},
                                                           {"adaptivecubic", ipAdaptiveCubic},
                                                           {"supportcubic", ipSupportCubic},
                                                           {"lightning", ipLightning},
                                                           {"zigzag", ipZigZag}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(InfillPattern)

static const t_config_enum_values s_keys_map_IroningType{{"top", int(IroningType::TopSurfaces)},
                                                         {"topmost", int(IroningType::TopmostOnly)},
                                                         {"solid", int(IroningType::AllSolid)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(IroningType)

static const t_config_enum_values s_keys_map_SlicingMode{{"regular", int(SlicingMode::Regular)},
                                                         {"even_odd", int(SlicingMode::EvenOdd)},
                                                         {"close_holes", int(SlicingMode::CloseHoles)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SlicingMode)

static const t_config_enum_values s_keys_map_SupportMaterialPattern{{"rectilinear", smpRectilinear},
                                                                    {"rectilinear-grid", smpRectilinearGrid},
                                                                    {"honeycomb", smpHoneycomb}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportMaterialPattern)

// "tree" is not here: handle_legacy migrates it to "organic" with a counter before a value is parsed,
// so nothing can reach the retired style through a name.
static const t_config_enum_values s_keys_map_SupportMaterialStyle{{"grid", smsGrid},
                                                                  {"snug", smsSnug},
                                                                  {"organic", smsOrganic},
                                                                  {"baobab", smsBaobab}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportMaterialStyle)

static const t_config_enum_values s_keys_map_SupportMaterialInterfacePattern{{"auto", smipAuto},
                                                                             {"rectilinear", smipRectilinear},
                                                                             {"concentric", smipConcentric}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportMaterialInterfacePattern)

static const t_config_enum_values s_keys_map_SupportBottomContactGap{{"no_gap", sbcgNoGap},
                                                                     {"half_layer", sbcgHalfLayer},
                                                                     {"full_layer", sbcgFullLayer}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportBottomContactGap)

static const t_config_enum_values s_keys_map_SupportTopContactGap{{"no_gap", stcgNoGap},
                                                                  {"half_layer", stcgHalfLayer},
                                                                  {"full_layer", stcgFullLayer},
                                                                  {"custom", stcgCustom}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportTopContactGap)

static const t_config_enum_values s_keys_map_SeamPosition{{"random", spRandom},
                                                          {"nearest", spNearest},
                                                          {"aligned", spAligned},
                                                          {"rear", spRear}};

CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SeamPosition)

static const t_config_enum_values s_keys_map_ColorMixingBaseExtruder{{"darkest", cmbeDarkest},
                                                                     {"lightest", cmbeLightest},
                                                                     {"volume_default", cmbeVolumeDefault}};

CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ColorMixingBaseExtruder)

static const t_config_enum_values s_keys_map_SeamNotchType{{"regular", sntRegular},
                                                           {"niptuck", sntNipTuck},
                                                           {"nip", sntNip},
                                                           {"tuck", sntTuck},
                                                           {"alternating", sntAlternating}};

CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SeamNotchType)

static const t_config_enum_values s_keys_map_ScarfSeamPlacement{
    {"nowhere", static_cast<int>(ScarfSeamPlacement::nowhere)},
    {"contours", static_cast<int>(ScarfSeamPlacement::countours)},
    {"everywhere", static_cast<int>(ScarfSeamPlacement::everywhere)}};

CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ScarfSeamPlacement)

static const t_config_enum_values s_keys_map_BrimType = {
    {"outer_only", btOuterOnly},
    {"inner_only", btInnerOnly},
    {"outer_and_inner", btOuterAndInner},
    {"brim_ears", btEar},  // Mouse ears - only at sharp corners
    {"painted", btPainted} // Manually painted brim areas
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(BrimType)

static const t_config_enum_values s_keys_map_DraftShield = {{"disabled", dsDisabled},
                                                            {"limited", dsLimited},
                                                            {"enabled", dsEnabled}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(DraftShield)

static const t_config_enum_values s_keys_map_LabelObjectsStyle = {{"disabled", int(LabelObjectsStyle::Disabled)},
                                                                  {"octoprint", int(LabelObjectsStyle::Octoprint)},
                                                                  {"firmware", int(LabelObjectsStyle::Firmware)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(LabelObjectsStyle)

static const t_config_enum_values s_keys_map_GCodeThumbnailsFormat = {{"PNG", int(GCodeThumbnailsFormat::PNG)},
                                                                      {"JPG", int(GCodeThumbnailsFormat::JPG)},
                                                                      {"QOI", int(GCodeThumbnailsFormat::QOI)},
                                                                      {"BTT_TFT", int(GCodeThumbnailsFormat::BTT_TFT)},
                                                                      {"COLPIC", int(GCodeThumbnailsFormat::COLPIC)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(GCodeThumbnailsFormat)

static const t_config_enum_values s_keys_map_ForwardCompatibilitySubstitutionRule = {
    {"disable", ForwardCompatibilitySubstitutionRule::Disable},
    {"enable", ForwardCompatibilitySubstitutionRule::Enable},
    {"enable_silent", ForwardCompatibilitySubstitutionRule::EnableSilent}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ForwardCompatibilitySubstitutionRule)

// Legacy configs may still reference "classic" - automatically upgrade to Athena (fixed-width)
static t_config_enum_values s_keys_map_PerimeterGeneratorType{
    {"arachne", int(PerimeterGeneratorType::Arachne)},
    {"athena", int(PerimeterGeneratorType::Athena)},
    {"classic", int(PerimeterGeneratorType::Athena)} // Legacy alias for Athena
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PerimeterGeneratorType)

static t_config_enum_values s_keys_map_TopOnePerimeterType{{"none", int(TopOnePerimeterType::None)},
                                                           {"top", int(TopOnePerimeterType::TopSurfaces)},
                                                           {"topmost", int(TopOnePerimeterType::TopmostOnly)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(TopOnePerimeterType)

static const t_config_enum_values s_keys_map_EnsureVerticalShellThickness{
    {"disabled", int(EnsureVerticalShellThickness::Disabled)},
    {"partial", int(EnsureVerticalShellThickness::Partial)},
    {"enabled", int(EnsureVerticalShellThickness::Enabled)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(EnsureVerticalShellThickness)

static const t_config_enum_values s_keys_map_CoolingSlowdownLogicType{
    {"uniform_cooling", int(CoolingSlowdownLogicType::UniformCooling)},
    {"consistent_surface", int(CoolingSlowdownLogicType::ConsistentSurface)},
    {"proportional", int(CoolingSlowdownLogicType::Proportional)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(CoolingSlowdownLogicType)

static const t_config_enum_values s_keys_map_ExtruderType{
    {"direct", int(ExtruderType::DirectDrive)},
    {"bowden", int(ExtruderType::Bowden)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ExtruderType)

static const t_config_enum_values s_keys_map_InterlockFlowDetection{
    {"precise", int(ifdPrecise)},
    {"standard", int(ifdStandard)},
    {"relaxed", int(ifdRelaxed)},
    {"minimal", int(ifdMinimal)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(InterlockFlowDetection)

static const t_config_enum_values s_keys_map_SerpentineRidges{
    {"aligned", int(srAligned)},
    {"staggered", int(srStaggered)},
    {"random", int(srRandom)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SerpentineRidges)

static const t_config_enum_values s_keys_map_SerpentineAimType{
    {"convergent", int(satConvergent)},
    {"perpendicular", int(satPerpendicular)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SerpentineAimType)

static void assign_printer_technology_to_unknown(t_optiondef_map &options, PrinterTechnology printer_technology)
{
    for (std::pair<const t_config_option_key, ConfigOptionDef> &kvp : options)
        if (kvp.second.printer_technology == ptUnknown)
            kvp.second.printer_technology = printer_technology;
}

PrintConfigDef::PrintConfigDef()
{
    this->init_common_params();
    assign_printer_technology_to_unknown(this->options, ptAny);
    this->init_fff_params();
    this->init_extruder_option_keys();
    assign_printer_technology_to_unknown(this->options, ptFFF);
    // Scope reasons name keys from every group, so this runs once all of them exist.
    this->init_scope_reasons();
    this->finalize();
}

void PrintConfigDef::init_common_params()
{
    ConfigOptionDef *def;

    def = this->add("printer_technology", coEnum);
    def->label = L("Printer technology");
    def->tooltip = L("Printer technology");
    def->set_enum<PrinterTechnology>({"FFF", "SLA"});
    def->set_default_value(new ConfigOptionEnum<PrinterTechnology>(ptFFF));

    def = this->add("bed_shape", coPoints);
    def->label = L("Build plate shape");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPoints{Vec2d(0, 0), Vec2d(200, 0), Vec2d(200, 200), Vec2d(0, 200)});

    def = this->add("bed_custom_texture", coString);
    def->label = L("Build plate custom texture");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("bed_custom_model", coString);
    def->label = L("Build plate custom model");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("elefant_foot_compensation", coFloat);
    def->label = L("Elephant foot compensation");
    def->category = L("Advanced");
    def->tooltip = L("The first layer will be shrunk in the XY plane by the configured value "
                     "to compensate for the 1st layer squish aka an Elephant Foot effect.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("thumbnails", coString);
    def->label = L("G-code thumbnails");
    def->tooltip = L(
        "Picture sizes to be stored into a .gcode / .bgcode file, in the following format: \"XxY/EXT, XxY/EXT, ...\"\n"
        "Currently supported extensions are PNG, QOI, JPG, BTT_TFT and COLPIC.");
    def->mode = comExpert;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionString("48x48/PNG, 160x160/PNG"));

    def = this->add("thumbnails_format", coEnum);
    def->label = L("Format of G-code thumbnails");
    def->tooltip = L(
        "Format of G-code thumbnails: PNG for best quality, JPG for smallest size, QOI for low memory firmware, "
        "BTT_TFT for BigTreeTech touchscreens, COLPIC for Elegoo Neptune-series on-screen previews");
    def->mode = comExpert;
    def->set_enum<GCodeThumbnailsFormat>({"PNG", "JPG", "QOI", "BTT_TFT", "COLPIC"});
    def->set_default_value(new ConfigOptionEnum<GCodeThumbnailsFormat>(GCodeThumbnailsFormat::PNG));

    def = this->add("layer_height", coFloat);
    def->label = L("Layer height");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("This setting controls the layer height used throughout the slice, except for the "
                     "first layer. Thinner layers give better accuracy but take more time to print. When "
                     "the height that fits a whole number of layers into 1 mm is a repeating decimal, enter "
                     "the rounded value and it is used as the exact fraction, so the layers stay aligned to "
                     "millimeter boundaries:\n\n"
                     "0.3333 = 3 layers/mm\n"
                     "0.1667 = 6 layers/mm\n"
                     "0.1429 = 7 layers/mm\n"
                     "0.1111 = 9 layers/mm\n\n"
                     "1, 2, 4, 5, 8, and 10 layers/mm are exact decimals and are used as entered.");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.3));

    def = this->add("color_mixing_base_layers", coInt);
    def->label = L("Color mixing base layers");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Number of initial layers that print with a single filament instead of color-mixed "
                     "dither. The bottom of a print is exposed (glass build plates, flipped prints) and the dither "
                     "pattern produces visible striping until the cycle has had several layers to converge. "
                     "Locking the base to one filament also keeps build plate adhesion uniform on the most critical "
                     "layers. Set to 0 to disable and start color mixing immediately on layer 1.");
    def->min = 0;
    def->max = 10;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("color_mixing_base_extruder", coEnum);
    def->label = L("Color mixing base filament");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Which loaded filament to use for the color mixing base layers (see above).\n"
                     "\u2022 Darkest: auto-pick the darkest loaded filament. Hides any dither artifacts and "
                     "tends to give the cleanest-looking bottom face.\n"
                     "\u2022 Lightest: auto-pick the brightest loaded filament. Useful when the bottom of "
                     "the print should look bright or be barely visible.\n"
                     "\u2022 Volume default: use whatever filament the volume is otherwise assigned to. Pick "
                     "this if you want explicit control through the volume's extruder setting.");
    def->set_enum<ColorMixingBaseExtruder>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"darkest", L("Darkest available")},
                                                                             {"lightest", L("Lightest available")},
                                                                             {"volume_default", L("Volume default")}});
    def->set_default_value(new ConfigOptionEnum<ColorMixingBaseExtruder>(cmbeDarkest));

    def = this->add("max_print_height", coFloat);
    def->label = L("Max print height");
    def->tooltip = L("Set this to the maximum height that can be reached by your extruder while printing.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 1200;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(200.0));

    def = this->add("print_host", coString);
    def->label = L("Hostname, IP or URL");
    def->tooltip = L("preFlight uploads G-code to the printer host at this address. Enter a hostname, an IP address "
                     "or a full URL. Add the port when the host does not listen on the default one, for example "
                     "192.168.1.50:7126 for a second Moonraker instance or octopi.local:5000 for OctoPrint without "
                     "its proxy. A host behind HAProxy with basic authentication takes the user name and password "
                     "in the URL: https://username:password@your-host-address/");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    // A Klipper host may serve its web interface apart from Moonraker; the Printer tab opens this address instead
    def = this->add("print_host_webui", coString);
    def->label = L("Web interface hostname, IP or URL");
    def->tooltip = L("Optional. The address the Printer tab opens when the web interface is served apart from "
                     "Moonraker, as on a multi-instance host where Mainsail or Fluidd is on port 80 and each "
                     "printer's Moonraker is on 7125, 7126 and so on. Enter a hostname, IP address, or URL. Add the "
                     "port number if not the default. Uploads always go to the host above. Leave "
                     "empty to open the host above in the Printer tab.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("printhost_apikey", coString);
    def->label = L("API Key / Password");
    def->tooltip = L("preFlight can upload G-code files to a printer host. This field should contain "
                     "the API Key or the password required for authentication.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("printhost_port", coString);
    def->label = L("Printer");
    def->tooltip = L("Name of the printer");
    def->gui_type = ConfigOptionDef::GUIType::select_close;
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("printhost_cafile", coString);
    def->label = L("HTTPS CA File");
    def->tooltip = L("Custom CA certificate file can be specified for HTTPS OctoPrint connections, in crt/pem format. "
                     "If left blank, the default OS CA certificate repository is used.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    // Options used by physical printers

    def = this->add("printhost_user", coString);
    def->label = L("User");
    //    def->tooltip = L("");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("printhost_password", coString);
    def->label = L("Password");
    //    def->tooltip = L("");
    def->gui_type = ConfigOptionDef::GUIType::password;
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    // Only available on Windows.
    def = this->add("printhost_ssl_ignore_revoke", coBool);
    def->label = L("Ignore HTTPS certificate revocation checks");
    def->tooltip = L("Ignore HTTPS certificate revocation checks in case of missing or offline distribution points. "
                     "One may want to enable this option for self signed certificates if connection fails.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("preset_names", coStrings);
    def->label = L("Printer preset names");
    def->tooltip = L("Names of presets related to the physical printer");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("printhost_authorization_type", coEnum);
    def->label = L("Authorization Type");
    //    def->tooltip = L("");
    def->set_enum<AuthorizationType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"key", L("API key")},
                                                                             {"user", L("HTTP digest")}});
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionEnum<AuthorizationType>(atKeyPassword));

    def = this->add("profile_vendor", coString);
    def->label = L("Profile vendor");
    def->tooltip = L("Name of profile vendor");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("profile_version", coString);
    def->label = L("Profile version");
    def->tooltip = L("Version of profile");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString(""));

    // temporary workaround for compatibility with older Slicer
    {
        def = this->add("preset_name", coString);
        def->set_default_value(new ConfigOptionString());
    }
}

void PrintConfigDef::init_fff_params()
{
    ConfigOptionDef *def;

    def = this->add("automatic_extrusion_widths", coBool);
    def->label = L("Auto extrusion widths");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Automatically calculates extrusion widths based on the nozzle diameter of the currently used extruder. "
        "This setting is essential for printing with different nozzle diameters.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("automatic_infill_combination", coBool);
    def->label = L("Automatic infill combination");
    def->category = L("Infill");
    def->tooltip = L(
        "This feature automatically combines infill of several layers and speeds up your print by extruding thicker "
        "infill layers while preserving thin perimeters, thus maintaining accuracy. "
        "Note: Combined layer height cannot exceed the nozzle diameter.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("automatic_infill_combination_max_layer_height", coFloatOrPercent);
    def->label = L("Automatic infill combination - Max layer height");
    def->category = L("Infill");
    def->tooltip = L(
        "Maximum layer height for combining infill when automatic infill combining is enabled. "
        "Maximum layer height could be specified either as an absolute in millimeters value or as a percentage of nozzle diameter. "
        "For printing with different nozzle diameters, it is recommended to use percentage value over absolute value.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(100., true));

    // Maximum extruder temperature, bumped to 1500 to support printing of glass.
    const int max_temp = 1500;
    def = this->add("avoid_crossing_curled_overhangs", coBool);
    def->label = L("Avoid crossing curled overhangs (Experimental)");
    // TRN PrintSettings: "Avoid crossing curled overhangs (Experimental)"
    def->tooltip = L("Plan travel moves such that the extruder avoids areas where the filament may be curled up. "
                     "This is mostly happening on steeper rounded overhangs and may cause a crash with the nozzle. "
                     "This feature slows down both the print and the G-code generation.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("avoid_crossing_perimeters", coBool);
    def->label = L("Avoid crossing perimeters");
    def->tooltip = L("Optimize travel moves in order to minimize the crossing of perimeters. "
                     "This is mostly useful with Bowden extruders which suffer from oozing. "
                     "This feature slows down both the print and the G-code generation.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("avoid_crossing_perimeters_max_detour", coFloatOrPercent);
    def->label = L("Avoid crossing perimeters - Max detour length");
    def->category = L("Layers and Perimeters");
    def->tooltip = L(
        "The maximum detour length for avoid crossing perimeters. "
        "If the detour is longer than this value, avoid crossing perimeters is not applied for this travel path. "
        "Detour length could be specified either as an absolute value or as percentage (for example 50%) of a direct travel path. "
        "Set to zero to disable.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 1000;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    def = this->add("bed_temperature", coInts);
    def->label = L("Other layers");
    def->tooltip = L("Build plate temperature for layers after the first one. "
                     "Set this to zero to keep the first layer build plate temperature for the entire print.");
    def->sidetext = L("°C");
    def->full_label = L("Build plate temperature");
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("chamber_temperature", coInts);
    // TRN: Label of a configuration parameter: Nominal chamber temperature.
    def->label = L("Nominal");
    def->full_label = L("Chamber temperature");
    def->tooltip = L("Required chamber temperature for the print.\nWhen set to zero, "
                     "the nominal chamber temperature is not set in the G-code.");
    def->sidetext = L("°C");
    def->min = 0;
    def->max = 1000;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("chamber_minimal_temperature", coInts);
    // TRN: Label of a configuration parameter: Minimal chamber temperature
    def->label = L("Minimal");
    def->full_label = L("Chamber minimal temperature");
    def->tooltip = L("Minimal chamber temperature that the printer waits for before the print starts. This allows "
                     "to start the print before the nominal chamber temperature is reached.\nWhen set to zero, "
                     "the minimal chamber temperature is not set in the G-code.");
    def->sidetext = L("°C");
    def->min = 0;
    def->max = 1000;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("bed_temperature_extruder", coInt);
    def->label = L("Build plate temperature by extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder which determines build plate temperatures. "
                     "Set to 0 to determine temperatures based on the first printing extruder "
                     "of the first and the second layers.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("before_layer_gcode", coString);
    def->label = L("Before layer change G-code");
    def->tooltip = L("This custom code is inserted at every layer change, right before the Z move. "
                     "Note that you can use placeholder variables for all preFlight settings as well "
                     "as [layer_num] and [layer_z].");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("between_objects_gcode", coString);
    def->label = L("Between objects G-code");
    def->tooltip = L(
        "This code is inserted between objects when using sequential printing. By default extruder and build plate temperature are reset using non-wait command; however if M104, M109, M140 or M190 are detected in this custom code, preFlight will not add temperature commands. Note that you can use placeholder variables for all preFlight settings, so you can put a \"M109 S[first_layer_temperature]\" command wherever you want.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("bottom_solid_layers", coInt);
    //TRN Print Settings: "Bottom solid layers"
    def->label = L_CONTEXT("Bottom", "Layers");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Number of solid layers to generate on bottom surfaces.");
    def->full_label = L("Bottom solid layers");
    def->min = 0;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("bottom_solid_min_thickness", coFloat);
    def->label = L_CONTEXT("Bottom", "Layers");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Sets the minimum thickness of the bottom shell. When Bottom solid layers is set too low to reach "
                     "it, more bottom solid layers are added.");
    def->full_label = L("Minimum bottom shell thickness");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("bridge_acceleration", coFloat);
    def->label = L("Bridge infill");
    def->tooltip = L("This is the acceleration your printer will use for bridge infill. "
                     "Set zero to disable acceleration control for bridge infill.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("overhang_perimeter_acceleration", coFloat);
    def->label = L("Overhang perimeters");
    def->category = L("Speed");
    def->tooltip = L("This is the acceleration your printer will use for inner perimeters printed over air, "
                     "extra perimeters over overhangs included. Set zero to use the perimeters acceleration.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("overhang_external_perimeter_acceleration", coFloat);
    def->label = L("Overhang external perimeters");
    def->category = L("Speed");
    def->tooltip = L("This is the acceleration your printer will use for external perimeters printed over air. "
                     "Set zero to use the external perimeters acceleration.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("bridge_angle", coFloat);
    def->label = L("Bridging angle");
    def->category = L("Infill");
    def->tooltip = L("Bridging angle override. If left to zero, the bridging angle will be calculated "
                     "automatically. Otherwise the provided angle will be used for all bridges. "
                     "Use 180° for zero angle.");
    def->sidetext = L("°");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("bridge_fan_speed", coInts);
    def->label = L("Bridge infill");
    def->tooltip = L("Fan speed for bridge infill extrusions. Used in both auto cooling and manual fan control modes.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{100});

    def = this->add("enable_manual_fan_speeds", coBools);
    def->label = L("Enable manual fan speeds");
    def->tooltip = L("When enabled, use the manual fan speed values below for each feature type. "
                     "This disables dynamic overhang fan speeds to prevent conflicting fan commands. "
                     "Useful for fine-tuned control over fan behavior per feature.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("manual_fan_speed_overhang_perimeter", coInts);
    def->label = L("Overhang perimeters");
    def->tooltip = L("Fan speed for inner overhang perimeters, extra perimeters over overhangs included. "
                     "Used in both auto cooling and manual fan modes. "
                     "In auto mode, this overrides the bridge fan speed specifically for inner overhang perimeters. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{100});

    def = this->add("manual_fan_speed_overhang_external_perimeter", coInts);
    def->label = L("Overhang external perimeters");
    def->tooltip = L("Fan speed for external overhang perimeters. Used in both auto cooling and manual fan modes. "
                     "In auto mode, this overrides the bridge fan speed specifically for external overhang perimeters. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{100});

    def = this->add("manual_fan_speed_interlocking_perimeter", coInts);
    def->label = L("Interlocking perimeters");
    def->tooltip = L("Fan speed for interlocking perimeters when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_serpentine", coInts);
    def->label = L("Serpentine");
    def->tooltip = L("Fan speed for serpentine extrusions when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_serpentine_overhang", coInts);
    def->label = L("Serpentine overhang");
    def->tooltip = L("Fan speed for overhanging serpentine extrusions when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{100});

    def = this->add("manual_fan_speed_external_perimeter", coInts);
    def->label = L("External perimeters");
    def->tooltip = L("Fan speed for external perimeters when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_perimeter", coInts);
    def->label = L("Internal perimeters");
    def->tooltip = L("Fan speed for internal perimeters when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_top_solid_infill", coInts);
    def->label = L("Top solid infill");
    def->tooltip = L("Fan speed for top solid infill when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_solid_infill", coInts);
    def->label = L("Solid infill");
    def->tooltip = L("Fan speed for solid infill (not top) when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_internal_infill", coInts);
    def->label = L("Sparse infill");
    def->tooltip = L("Fan speed for sparse internal infill when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_ironing", coInts);
    def->label = L("Ironing");
    def->tooltip = L("Fan speed for ironing passes when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_skirt", coInts);
    def->label = L("Skirt/Brim");
    def->tooltip = L("Fan speed for skirt and brim when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_support_material", coInts);
    def->label = L("Support material");
    def->tooltip = L("Fan speed for support material when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("manual_fan_speed_support_interface", coInts);
    def->label = L("Support interface");
    def->tooltip = L("Fan speed for support interface when auto cooling is disabled. "
                     "Set to 0 to use no fan for this feature type.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("print_flow_ratio", coPercent);
    def->label = L("Flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("Multiplies the filament's Extrusion multiplier, so at 90% the print uses 10% less material. "
                     "To correct a filament's flow, change Extrusion multiplier in Filament Settings instead.");
    def->sidetext = L("%");
    def->min = 50;
    def->max = 150;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("bridge_flow_ratio", coFloat);
    def->label = L("Bridge flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of plastic for bridging. "
                     "You can decrease it slightly to pull the extrudates and prevent sagging, "
                     "although default settings are usually good and you should experiment "
                     "with cooling (use a fan) before tweaking this.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("bridge_extrusion_width", coFloatOrPercent);
    def->label = L("Bridge infill");
    def->category = L("Extrusion Width");
    def->tooltip = L("Sets the extrusion width of bridge infill. A bridge prints in mid-air and cannot squish against "
                     "the layer below, so a width close to the nozzle diameter prints better than the wider solid "
                     "infill width. At 0 the solid infill width is used, and a percentage is taken of the nozzle "
                     "diameter or the layer height, as Percentages relative to nozzle size sets. preFlight uses this "
                     "width as a target and fits each bridge's lines between 80% and 120% of it, so they fill the "
                     "whole bridge from wall to wall.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("top_one_perimeter_type", coEnum);
    def->label = L("Single perimeter on top surfaces");
    def->category = L("Layers and Perimeters");
    def->tooltip = L(
        "Use only one perimeter on flat top surface, to give more space to the top infill pattern. Could be applied on topmost surface or all top surfaces.");
    def->mode = comExpert;
    def->set_enum<TopOnePerimeterType>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"none", L("Disabled")}, {"top", L("All top surfaces")}, {"topmost", L("Topmost surface only")}});
    def->set_default_value(new ConfigOptionEnum<TopOnePerimeterType>(TopOnePerimeterType::None));

    def = this->add("only_one_perimeter_first_layer", coBool);
    def->label = L("Only one perimeter on first layer");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Use only one perimeter on the first layer.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("bridge_speed", coFloat);
    def->label = L("Bridge infill");
    def->category = L("Speed");
    def->tooltip = L("Speed for printing bridge infill.");
    def->sidetext = L("mm/s");
    def->aliases = {"bridge_feed_rate"};
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(60));

    def = this->add("overhang_perimeter_speed", coFloatOrPercent);
    def->label = L("Overhang perimeters");
    def->category = L("Speed");
    def->tooltip = L("Speed for inner perimeters printed over air. Enter mm/s, or a percentage (for example: 50%) "
                     "of the perimeters speed above. If that speed is automatic, the percentage applies to the "
                     "automatic speed. Set to zero to use the perimeters speed.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "perimeter_speed";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("overhang_external_perimeter_speed", coFloatOrPercent);
    def->label = L("Overhang external perimeters");
    def->category = L("Speed");
    def->tooltip = L("Speed for external perimeters printed over air. Enter mm/s, or a percentage (for example: 50%) "
                     "of the external perimeters speed above. If that speed is automatic, the percentage applies to "
                     "the automatic speed. Set to zero to use the external perimeters speed.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "external_perimeter_speed";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("over_bridge_speed", coFloatOrPercent);
    // TRN: Label for speed used to print infill above bridges.
    def->label = L("Over bridges");
    def->category = L("Speed");
    def->tooltip = L("Speed for printing solid infill above bridges. "
                     "Set to 0 to use solid infill speed. "
                     "If set as percentage, the speed is calculated over solid infill speed.");
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("enable_dynamic_overhang_speeds", coBool);
    def->label = L("Enable dynamic overhang speeds");
    def->category = L("Speed");
    def->tooltip = L("This setting enables dynamic speed control on overhangs.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    // Two sets of four bands, one per wall kind: overhang_speed_N for inner perimeters (extra perimeters
    // over overhangs included), external_overhang_speed_N for external perimeters and serpentine walls.
    // Each band's line shows both fields, labelled by wall kind; the full label names band and kind.
    // TRN PrintSettings : "Dynamic overhang speed"
    auto overhang_speed_setting_description = L(
        "Overhang size is expressed as the percentage of the extrusion that is unsupported by the previous layer: "
        "100% is fully unsupported (floating extrusion, bridge), while 0% is fully supported (no overhang). "
        "Speeds for overhang sizes in between are calculated via linear interpolation. "
        "These speeds apply to inner perimeters, extra perimeters over overhangs included. "
        "If set as percentage, the speed is calculated over the perimeter speed. "
        "Note that the speeds generated to gcode will never exceed the max volumetric flow value.");
    // TRN PrintSettings : "Dynamic overhang speed"
    auto external_overhang_speed_setting_description = L(
        "Overhang size is expressed as the percentage of the extrusion that is unsupported by the previous layer: "
        "100% is fully unsupported (floating extrusion, bridge), while 0% is fully supported (no overhang). "
        "Speeds for overhang sizes in between are calculated via linear interpolation. "
        "These speeds apply to external perimeters and serpentine walls. "
        "If set as percentage, the speed is calculated over the external perimeter speed. "
        "Note that the speeds generated to gcode will never exceed the max volumetric flow value.");

    def = this->add("overhang_speed_0", coFloatOrPercent);
    def->label = L("Perimeters");
    def->full_label = L("Speed at 100% overhang (perimeters)");
    def->category = L("Speed");
    def->tooltip = overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(40, true));

    def = this->add("overhang_speed_1", coFloatOrPercent);
    def->label = L("Perimeters");
    def->full_label = L("Speed at 75% overhang (perimeters)");
    def->category = L("Speed");
    def->tooltip = overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(55, true));

    def = this->add("overhang_speed_2", coFloatOrPercent);
    def->label = L("Perimeters");
    def->full_label = L("Speed at 50% overhang (perimeters)");
    def->category = L("Speed");
    def->tooltip = overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(70, true));

    def = this->add("overhang_speed_3", coFloatOrPercent);
    def->label = L("Perimeters");
    def->full_label = L("Speed at 25% overhang (perimeters)");
    def->category = L("Speed");
    def->tooltip = overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(85, true));

    def = this->add("external_overhang_speed_0", coFloatOrPercent);
    def->label = L("External perimeters");
    def->full_label = L("Speed at 100% overhang (external perimeters)");
    def->category = L("Speed");
    def->tooltip = external_overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(40, true));

    def = this->add("external_overhang_speed_1", coFloatOrPercent);
    def->label = L("External perimeters");
    def->full_label = L("Speed at 75% overhang (external perimeters)");
    def->category = L("Speed");
    def->tooltip = external_overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(55, true));

    def = this->add("external_overhang_speed_2", coFloatOrPercent);
    def->label = L("External perimeters");
    def->full_label = L("Speed at 50% overhang (external perimeters)");
    def->category = L("Speed");
    def->tooltip = external_overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(70, true));

    def = this->add("external_overhang_speed_3", coFloatOrPercent);
    def->label = L("External perimeters");
    def->full_label = L("Speed at 25% overhang (external perimeters)");
    def->category = L("Speed");
    def->tooltip = external_overhang_speed_setting_description;
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(85, true));

    def = this->add("enable_dynamic_fan_speeds", coBools);
    def->label = L("Enable dynamic fan speeds");
    def->tooltip = L("Enables dynamic fan speed control on overhangs, set by the four bands below. "
                     "The bands apply on top of the layer's automatic fan speed and are scaled by the fan "
                     "ramp on its layers.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBools{false});

    // TRN FilamentSettings : "Dynamic fan speeds"
    // Same overhang definition as the print page's overhang speed bands: the percentage counts the
    // unsupported part of the extrusion, so band 0 is the fully unsupported extrusion.
    auto fan_speed_setting_description = L(
        "Overhang size is expressed as the percentage of the extrusion that is unsupported by the previous layer: "
        "100% is fully unsupported (floating extrusion, bridge), while 0% is fully supported (no overhang). "
        "Fan speeds for overhang sizes in between are calculated via linear interpolation. "
        "A fully supported extrusion uses the layer's normal fan speed. "
        "A band never prints below the layer's fan (the minimum fan speed when the fan is kept always on, more on a "
        "short layer under automatic cooling) and is not limited by the Auto max fan speed.");

    def = this->add("overhang_fan_speed_0", coInts);
    def->label = L("Fan speed at 100% overhang");
    def->tooltip = fan_speed_setting_description;
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("overhang_fan_speed_1", coInts);
    def->label = L("Fan speed at 75% overhang");
    def->tooltip = fan_speed_setting_description;
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("overhang_fan_speed_2", coInts);
    def->label = L("Fan speed at 50% overhang");
    def->tooltip = fan_speed_setting_description;
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("overhang_fan_speed_3", coInts);
    def->label = L("Fan speed at 25% overhang");
    def->tooltip = fan_speed_setting_description;
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("brim_width", coFloat);
    def->label = L("Brim width");
    def->category = L("Skirt and brim");
    def->tooltip = L("The horizontal width of the brim that will be printed around each object on the first layer. "
                     "No brim is printed with a raft. Use First layer expansion to widen the raft instead.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 200;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("brim_type", coEnum);
    def->label = L("Brim type");
    def->category = L("Skirt and brim");
    def->tooltip = L("The places where the brim will be printed around each object on the first layer.");
    def->set_enum<BrimType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"painted", L("Advanced mouse ears")},
                                                                             {"brim_ears", L("Auto mouse ears")},
                                                                             {"outer_only", L("Outer brim only")},
                                                                             {"inner_only", L("Inner brim only")},
                                                                             {"outer_and_inner",
                                                                              L("Outer and inner brim")}});
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<BrimType>(btPainted));

    def = this->add("brim_separation", coFloat);
    def->label = L("Brim separation gap");
    def->category = L("Skirt and brim");
    def->tooltip = L(
        "Offset of brim from the printed object. The offset is applied after the elephant foot compensation.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.f));

    def = this->add("brim_ears_max_angle", coFloat);
    def->label = L("Brim ear max angle");
    def->category = L("Skirt and brim");
    def->tooltip = L("Maximum angle to let a brim ear appear. "
                     "If set to 0, no brim will be created. "
                     "If set to ~180, brim will be created on everything but straight sections.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 180;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(125));

    def = this->add("brim_ears_detection_length", coFloat);
    def->label = L("Brim ear detection radius");
    def->category = L("Skirt and brim");
    def->tooltip = L("The geometry will be decimated before detecting sharp angles. "
                     "This parameter indicates the minimum length of the deviation for the decimation. "
                     "0 to deactivate.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("colorprint_heights", coFloats);
    def->label = L("Colorprint height");
    def->tooltip = L("Heights at which a filament change is to occur.");
    def->set_default_value(new ConfigOptionFloats{});

    def = this->add("compatible_printers", coStrings);
    def->label = L("Compatible printers");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("compatible_printers_condition", coString);
    def->label = L("Compatible printers condition");
    def->tooltip = L("A boolean expression using the configuration values of an active printer profile. "
                     "If this expression evaluates to true, this profile is considered compatible "
                     "with the active printer profile.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("compatible_prints", coStrings);
    def->label = L("Compatible print profiles");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("compatible_prints_condition", coString);
    def->label = L("Compatible print profiles condition");
    def->tooltip = L("A boolean expression using the configuration values of an active print profile. "
                     "If this expression evaluates to true, this profile is considered compatible "
                     "with the active print profile.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    // The following value is to be stored into the project file (AMF, 3MF, Config ...)
    // and it contains a sum of "compatible_printers_condition" values over the print and filament profiles.
    def = this->add("compatible_printers_condition_cummulative", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;
    def = this->add("compatible_prints_condition_cummulative", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("complete_objects", coBool);
    def->label = L("Complete individual objects");
    def->tooltip = L("When printing multiple objects or copies, this feature will complete "
                     "each object before moving onto next one (and starting it from its bottom layer). "
                     "This feature is useful to avoid the risk of ruined prints. "
                     "preFlight warns about and prevents extruder collisions, but beware.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("cooling", coBools);
    def->label = L("Enable auto cooling");
    def->tooltip = L("This flag enables the automatic cooling logic that adjusts print speed "
                     "and fan speed according to layer printing time.");
    def->set_default_value(new ConfigOptionBools{true});

    def = this->add("cooling_slowdown_logic", coEnums);
    def->label = L("Cooling slowdown logic");
    def->tooltip = L(
        "Determines how the printer slows down layer printing when the minimum layer time isn't reached. "
        "'Consistent surface' first tries to preserve the print speeds of the first two perimeters by slowing all other features. "
        "Only if this isn't sufficient, it also slows down those first two perimeters. "
        "'Uniform cooling' slows down all print features, including the first two perimeters.");
    def->set_enum<CoolingSlowdownLogicType>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"uniform_cooling", L("Uniform cooling")},
        {"consistent_surface", L("Consistent surface")},
    });
    def->set_default_value(new ConfigOptionEnums<CoolingSlowdownLogicType>{CoolingSlowdownLogicType::UniformCooling});

    def = this->add("cooling_perimeter_transition_distance", coFloats);
    def->label = L("Perimeter transition distance");
    def->tooltip = L(
        "Distance in millimeters before non-slowed perimeters where the original unslowed print speed is restored. "
        "This reduces print quality issues when transitioning from heavily slowed feature to fast perimeter printing.");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{0.0});

    def = this->add("cooling_tube_retraction", coFloat);
    def->label = L("Cooling tube position");
    def->tooltip = L("Distance of the center-point of the cooling tube from the extruder tip.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(91.5));

    def = this->add("cooling_tube_length", coFloat);
    def->label = L("Cooling tube length");
    def->tooltip = L("Length of the cooling tube to limit space for cooling moves inside it.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5.));

    def = this->add("default_acceleration", coFloat);
    def->label = L("Default");
    def->tooltip = L("This is the acceleration your printer will be reset to after "
                     "the role-specific acceleration values are used (perimeter/infill). "
                     "Set zero to prevent resetting acceleration at all.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("default_filament_profile", coStrings);
    def->label = L("Default filament profile");
    def->tooltip = L("Default filament profile associated with the current printer profile. "
                     "On selection of the current printer profile, this filament profile will be activated.");
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("default_print_profile", coString);
    def->label = L("Default print profile");
    def->tooltip = L("Default print profile associated with the current printer profile. "
                     "On selection of the current printer profile, this print profile will be activated.");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("disable_fan_first_layers", coInts);
    def->label = L("Disable fan for the first");
    def->tooltip = L("You can set this to a positive value to disable fan at all "
                     "during the first layers, so that it does not make adhesion worse.");
    def->sidetext = L("layers");
    def->min = 0;
    def->max = 1000;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{3});

    def = this->add("dont_support_bridges", coBool);
    def->label = L("Don't support bridges");
    def->category = L("Support material");
    def->tooltip = L("Experimental option for preventing support material from being generated "
                     "under bridged areas.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("duplicate_distance", coFloat);
    def->label = L("Distance between copies");
    def->tooltip = L("Distance used for the auto-arrange feature of the plater.");
    def->sidetext = L("mm");
    def->aliases = {"multiply_distance"};
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(6));

    def = this->add("end_gcode", coString);
    def->label = L("End G-code");
    def->tooltip = L("This end procedure is inserted at the end of the output file. "
                     "Note that you can use placeholder variables for all preFlight settings.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("end_filament_gcode", coStrings);
    def->label = L("End G-code");
    def->tooltip = L("This end procedure is inserted at the end of the output file, before the printer end gcode (and "
                     "before any toolchange from this filament in case of multimaterial printers). "
                     "Note that you can use placeholder variables for all preFlight settings. "
                     "If you have multiple extruders, the gcode is processed in extruder order.");
    def->multiline = true;
    def->full_width = true;
    def->height = 120;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("ensure_vertical_shell_thickness", coEnum);
    def->label = L("Ensure vertical shell thickness");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Add solid infill near sloping surfaces to guarantee the vertical shell thickness "
                     "(top+bottom solid layers).");
    def->set_enum<EnsureVerticalShellThickness>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"disabled", L("Disabled")},
        // TRN: This is a drop-down option for 'Ensure vertical shell thickness' parameter.
        {"partial", L("Partial")},
        {"enabled", L("Enabled")},
    });
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<EnsureVerticalShellThickness>(EnsureVerticalShellThickness::Enabled));

    auto def_top_fill_pattern = def = this->add("top_fill_pattern", coEnum);
    def->label = L("Top solid fill pattern");
    def->category = L("Infill");
    def->tooltip = L(
        "Fill pattern for top infill. This only affects the top visible layer, and not its adjacent solid shells.");
    // solid_fill_pattern is a key of its own (the internal solid pattern), so it is neither a
    // command-line nor a legacy alias of the top and bottom patterns.
    def->cli = "top-fill-pattern|external-fill-pattern";
    def->set_enum<InfillPattern>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"rectilinear", L("Rectilinear")},
        {"monotonic", L("Monotonic")},
        {"monotoniclines", L("Monotonic Lines")},
        {"alignedrectilinear", L("Aligned Rectilinear")},
        {"alignedmonotonic", L("Aligned Monotonic")},
        {"concentric", L("Concentric")},
        {"hilbertcurve", L("Hilbert Curve")},
        {"archimedeanchords", L("Archimedean Chords")},
        {"octagramspiral", L("Octagram Spiral")}});

    def->aliases = {"external_fill_pattern"};
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipMonotonic));

    def = this->add("bottom_fill_pattern", coEnum);
    def->label = L("Bottom solid fill pattern");
    def->category = L("Infill");
    def->tooltip = L(
        "Fill pattern for bottom infill. This only affects the bottom external visible layer, and not its adjacent solid shells.");
    def->cli = "bottom-fill-pattern|external-fill-pattern";
    def->enum_def = Luminary::clonable_ptr<Luminary::ConfigOptionEnumDef>(def_top_fill_pattern->enum_def->clone());
    def->aliases = def_top_fill_pattern->aliases;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipMonotonic));

    def = this->add("external_perimeter_extrusion_width", coFloatOrPercent);
    def->label = L("External perimeters");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to set a manual extrusion width for external perimeters. "
        "If left zero, default extrusion width will be used if set, otherwise 1.125 x nozzle diameter will be used. "
        "If expressed as percentage (for example 200%), it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("external_perimeter_speed", coFloatOrPercent);
    def->label = L("External perimeters");
    def->category = L("Speed");
    def->tooltip = L("This separate setting will affect the speed of external perimeters (the visible ones). "
                     "If expressed as percentage (for example: 80%) it will be calculated "
                     "on the perimeters speed setting above. Set to zero for auto.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "perimeter_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(50, true));

    def = this->add("external_perimeters_first", coBool);
    def->label = L("External perimeters first");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Print contour perimeters from the outermost one to the innermost one "
                     "instead of the default inverse order.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("extra_perimeters", coBool);
    def->label = L("Extra perimeters if needed");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Add more perimeters when needed for avoiding gaps in sloping walls. "
                     "preFlight keeps adding perimeters until more than 70% of the loop immediately above "
                     "is supported.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("extra_perimeters_on_overhangs", coBool);
    def->label = L("Extra perimeters on overhangs (Experimental)");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Detect overhang areas where bridges cannot be anchored, and fill them with "
                     "extra perimeter paths. These paths are anchored to the nearby non-overhang area when possible.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("extruder", coInt);
    def->label = L("Extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use (unless more specific extruder settings are specified). "
                     "This value overrides perimeter and infill extruders, but not the support extruders.");
    def->min = 0; // 0 = inherit defaults
    def->set_enum_labels(ConfigOptionDef::GUIType::i_enum_open,
                         {L("default"), "1", "2", "3", "4", "5"}); // override label for item 0

    def = this->add("extruder_clearance_height", coFloat);
    def->label = L("Height");
    def->tooltip = L(
        "Only used when Complete individual objects is enabled in Print Settings > Output options. Set this to the "
        "vertical distance between your nozzle tip and (usually) the X carriage rods. Used to check for collisions "
        "with previously printed objects and to prevent them when arranging.\n"
        "The value is ignored for printers that come with more detailed extruder models.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(20));

    def = this->add("extruder_clearance_radius", coFloat);
    def->label = L("Radius");
    def->tooltip = L(
        "Only used when Complete individual objects is enabled in Print Settings > Output options. Set this to a "
        "radius of a nozzle-centered cylinder big enough to enclose the extruder assembly. Used to check for "
        "collisions with previously printed objects and to prevent them when arranging.\n"
        "The value is ignored for printers that come with more detailed extruder models.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(20));

    def = this->add("extruder_colour", coStrings);
    def->label = L("Extruder color");
    def->tooltip = L("Used only in the preFlight interface as a visual aid.");
    def->gui_type = ConfigOptionDef::GUIType::color;
    // Empty string means no color assigned yet.
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("extruder_offset", coPoints);
    def->label = L("Extruder offset");
    def->tooltip = L("If your firmware doesn't handle the extruder displacement you need the G-code "
                     "to take it into account. This option lets you specify the displacement of each extruder "
                     "with respect to the first one. It expects positive coordinates (they will be subtracted "
                     "from the XY coordinate).");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPoints{Vec2d(0, 0)});

    def = this->add("extrusion_axis", coString);
    def->label = L("Extrusion axis");
    def->tooltip = L("Use this option to set the axis letter associated to your printer's extruder "
                     "(usually E but some printers use A).");
    def->set_default_value(new ConfigOptionString("E"));

    def = this->add("extrusion_multiplier", coFloats);
    def->label = L("Extrusion multiplier");
    def->tooltip = L("This factor changes the amount of flow proportionally. You may need to tweak "
                     "this setting to get nice surface finish and correct single wall widths. "
                     "Usual values are between 0.9 and 1.1. If you think you need to change this more, "
                     "check filament diameter and your firmware E steps.");
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{1.});

    def = this->add("extrusion_width_percent_of_nozzle", coBool);
    def->label = L("Percentages relative to nozzle size");
    def->category = L("Extrusion Width");
    def->tooltip = L("When enabled, percentage values in extrusion width fields are computed as a percentage "
                     "of the nozzle diameter. When disabled, they are computed as a percentage of the layer height "
                     "(legacy behavior).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("extrusion_width", coFloatOrPercent);
    def->label = L("Default extrusion width");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to allow a manual extrusion width. "
        "If left to zero, extrusion widths are derived from the nozzle diameter "
        "(see the tooltips for perimeter extrusion width, infill extrusion width etc). "
        "If expressed as percentage (for example: 230%), it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max = 1000;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("fan_always_on", coBools);
    def->label = L("Keep fan always on");
    def->tooltip = L("If this is enabled, fan will never be disabled and will be kept running at least "
                     "at its minimum speed. Useful for PLA, harmful for ABS.");
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("fan_below_layer_time", coInts);
    def->label = L("Enable fan if layer print time is below");
    def->tooltip = L("If layer print time is estimated below this number of seconds, fan will be enabled "
                     "and its speed will be calculated by interpolating the minimum and maximum speeds.");
    def->sidetext = L("approximate seconds");
    def->min = 0;
    def->max = 1000;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{60});

    def = this->add("fan_lowest_speed", coInts);
    def->label = L("Lowest running speed");
    def->tooltip = L("The lowest speed this fan runs at. A fan command above 0 and below it is written at this value; "
                     "0 keeps the fan off. Auto cooling, the bridge infill fan, the overhang fan bands and manual fan "
                     "controls all conform to it, so the firmware's own minimum (Klipper's off_below, Marlin's "
                     "FAN_MIN_PWM) is not needed for these commands.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("fan_spinup_time", coInts);
    def->label = L("Spin-up time");
    def->tooltip = L("Time in milliseconds for the part cooling fan to spin up from 0% to 100%. "
                     "This enables physics-based fan speed compensation: fan commands are issued earlier "
                     "so the fan reaches target speed exactly when needed (e.g., at overhang/bridge start). "
                     "The actual lead time is calculated proportionally based on the speed change magnitude. "
                     "Set to 0 to disable this feature. "
                     "Typical values: 300-1000ms for small blower fans, check your fan's datasheet or measure.");
    def->sidetext = L("ms");
    def->min = 0;
    def->max = 5000;
    def->step = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{500});

    def = this->add("fan_spinup_response_type", coEnums);
    def->label = L("Fan response type");
    def->tooltip = L("Acceleration profile of your part cooling fan. Affects how early the fan command is issued.\n"
                     "• Axial fan: Fast response, typical small axial fans\n"
                     "• Blower: Moderate response, typical small radial blowers\n"
                     "• High-inertia: Slow response, high-static-pressure blowers");
    def->set_enum<FanSpinupResponseType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"axial", L("Axial fan (fast)")},
                                                                             {"blower", L("Blower (moderate)")},
                                                                             {"high_inertia",
                                                                              L("High-inertia (slow)")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnums<FanSpinupResponseType>{FanSpinupResponseType::fsrtBlower});

    def = this->add("fan_spinup_bridge_infill", coBools);
    def->label = L("Bridge infill");
    def->tooltip = L("Enable early fan spin-up before bridge infill. "
                     "When enabled, the fan command is issued early enough for the fan to reach target speed "
                     "before the bridge begins. Requires Spin-up time > 0.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{true});

    def = this->add("fan_spinup_overhang_perimeter", coBools);
    def->label = L("Overhang perimeters");
    def->tooltip = L("Enable early fan spin-up before inner overhang perimeters. "
                     "When enabled, the fan command is issued early enough for the fan to reach target speed "
                     "before the overhang begins. Requires Spin-up time > 0.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("fan_spinup_overhang_external_perimeter", coBools);
    def->label = L("Overhang external perimeters");
    def->tooltip = L("Enable early fan spin-up before external overhang perimeters. "
                     "When enabled, the fan command is issued early enough for the fan to reach target speed "
                     "before the overhang begins. Requires Spin-up time > 0.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("fan_spinup_serpentine_overhang", coBools);
    def->label = L("Serpentine overhang");
    def->tooltip = L("Enable early fan spin-up before overhanging serpentine extrusions. "
                     "When enabled, the fan command is issued early enough for the fan to reach target speed "
                     "before the overhang begins. Requires Spin-up time > 0.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("filament_colour", coStrings);
    def->label = L("Color");
    def->tooltip = L("Used only in the preFlight interface as a visual aid.");
    def->gui_type = ConfigOptionDef::GUIType::color;
    def->set_default_value(new ConfigOptionStrings{"#29B2B2"});

    def = this->add("filament_transmission_distance", coFloats);
    def->label = L("Transmission distance");
    def->tooltip = L("How deep light penetrates this filament before it appears fully opaque, in millimetres. "
                     "Lower values = more opaque (the filament's color saturates over a thinner stack of layers). "
                     "Higher values = more translucent (color builds up gradually as more material stacks on top). "
                     "Color Mixing uses this to predict the blended color of stacked filament layers, so accurate "
                     "values produce accurate previews. "
                     "Measure with the preFlight TD1S sensor for precise results, or leave at the 4.0 default if "
                     "you have not measured -- this works reasonably for most opaque PLA but can be off for "
                     "translucent, silk, or specialty filaments.");
    def->sidetext = L("mm");
    def->min = 0.1f;
    def->max = 20.0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{4.0});

    def = this->add("filament_notes", coStrings);
    def->label = L("Filament notes");
    def->tooltip = L("You can put your notes regarding the filament here.");
    def->multiline = true;
    def->full_width = true;
    def->height = 13;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings{""});

    // Legacy alias - kept for preset compatibility and pre/post-processing scripts
    def = this->add("filament_max_volumetric_speed", coFloats);
    def->label = L("Max volumetric flow");
    def->tooltip = L("Maximum volumetric flow (mm³/s) this filament can sustain. "
                     "Used by Auto speed to calculate print move speeds. "
                     "Also caps all print speeds regardless of Auto speed.");
    def->sidetext = L("mm³/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    // Alias for filament_max_volumetric_speed with the correct name
    def = this->add("filament_max_volumetric_flow", coFloats);
    def->label = L("Max volumetric flow");
    def->tooltip = L("Maximum volumetric flow (mm³/s) this filament can sustain. "
                     "Used by Auto speed to calculate print move speeds. "
                     "Also caps all print speeds regardless of Auto speed.");
    def->sidetext = L("mm³/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_max_print_speed", coFloats);
    def->label = L("Max print speed");
    def->tooltip = L("Overrides the print profile's Max print speed for auto speed calculations. "
                     "Set to zero to use the print profile's value.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_infill_max_speed", coFloats);
    def->label = L("Max non-crossing infill speed");
    def->tooltip = L("Maximum speed allowed for this filament while printing infill without "
                     "any self intersections in a single layer. "
                     "Set to zero for no limit.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_infill_max_crossing_speed", coFloats);
    def->label = L("Max crossing infill speed");
    def->tooltip = L("Maximum speed allowed for this filament while printing infill with "
                     "self intersections in a single layer. "
                     "Set to zero for no limit.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    // The high-flow twins of the four keys above, used on an extruder whose installed nozzle is high
    // flow; zero means the standard value
    def = this->add("filament_max_volumetric_flow_high_flow", coFloats);
    def->label = L("Max volumetric flow");
    def->tooltip = L("Maximum volumetric flow (mm³/s) this filament can sustain. "
                     "Used by Auto speed to calculate print move speeds. "
                     "Also caps all print speeds regardless of Auto speed. "
                     "Used instead of the standard value on an extruder whose installed nozzle is high flow; "
                     "zero uses the standard value.");
    def->sidetext = L("mm³/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_max_print_speed_high_flow", coFloats);
    def->label = L("Max print speed");
    def->tooltip = L("Overrides the print profile's Max print speed for auto speed calculations. "
                     "Used instead of the standard value on an extruder whose installed nozzle is high flow; "
                     "zero uses the standard value.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_infill_max_speed_high_flow", coFloats);
    def->label = L("Max non-crossing infill speed");
    def->tooltip = L("Maximum speed allowed for this filament while printing infill without "
                     "any self intersections in a single layer. "
                     "Used instead of the standard value on an extruder whose installed nozzle is high flow; "
                     "zero uses the standard value.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_infill_max_crossing_speed_high_flow", coFloats);
    def->label = L("Max crossing infill speed");
    def->tooltip = L("Maximum speed allowed for this filament while printing infill with "
                     "self intersections in a single layer. "
                     "Used instead of the standard value on an extruder whose installed nozzle is high flow; "
                     "zero uses the standard value.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_loading_speed", coFloats);
    def->label = L("Loading speed");
    def->tooltip = L("Speed used for loading the filament on the wipe tower.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{28.});

    def = this->add("filament_loading_speed_start", coFloats);
    def->label = L("Loading speed at the start");
    def->tooltip = L("Speed used at the very beginning of loading phase.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{3.});

    def = this->add("filament_unloading_speed", coFloats);
    def->label = L("Unloading speed");
    def->tooltip = L("Speed used for unloading the filament on the wipe tower (does not affect "
                     " initial part of unloading just after ramming).");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{90.});

    def = this->add("filament_unloading_speed_start", coFloats);
    def->label = L("Unloading speed at the start");
    def->tooltip = L("Speed used for unloading the tip of the filament immediately after ramming.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{100.});

    def = this->add("filament_toolchange_delay", coFloats);
    def->label = L("Delay after unloading");
    def->tooltip = L("Time to wait after the filament is unloaded. "
                     "May help to get reliable toolchanges with flexible materials "
                     "that may need more time to shrink to original dimensions.");
    def->sidetext = L("s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_stamping_loading_speed", coFloats);
    def->label = L("Stamping loading speed");
    def->tooltip = L("Speed used for stamping.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{20.});

    def = this->add("filament_stamping_distance", coFloats);
    def->label = L("Stamping distance measured from the center of the cooling tube");
    def->tooltip = L(
        "If set to nonzero value, filament is moved toward the nozzle between the individual cooling moves (\"stamping\"). "
        "This option configures how long this movement should be before the filament is retracted again.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_cooling_moves", coInts);
    def->label = L("Number of cooling moves");
    def->tooltip = L("Filament is cooled by being moved back and forth in the "
                     "cooling tubes. Specify desired number of these moves.");
    def->max = 0;
    def->max = 20;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{4});

    def = this->add("filament_cooling_initial_speed", coFloats);
    def->label = L("Speed of the first cooling move");
    def->tooltip = L("Cooling moves are gradually accelerating beginning at this speed.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{2.2});

    def = this->add("filament_minimal_purge_on_wipe_tower", coFloats);
    def->label = L("Minimal purge on wipe tower");
    def->tooltip = L(
        "After a tool change, the exact position of the newly loaded filament inside "
        "the nozzle may not be known, and the filament pressure is likely not yet stable. "
        "Before purging the print head into an infill or a sacrificial object, preFlight always primes "
        "this amount of material into the wipe tower to produce successive infill or sacrificial object extrusions reliably.");
    def->sidetext = L("mm³");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{15.});

    def = this->add("filament_cooling_final_speed", coFloats);
    def->label = L("Speed of the last cooling move");
    def->tooltip = L("Cooling moves are gradually accelerating towards this speed.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{3.4});

    def = this->add("filament_purge_multiplier", coPercents);
    def->label = L("Purge volume multiplier");
    def->tooltip = L("Scales the purging volume on the wipe tower for this filament. The volume itself is set by "
                     "Purging volume in Printer Settings. A project can override it with its own values.");
    def->sidetext = L("%");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionPercents{100});

    def = this->add("filament_load_time", coFloats);
    def->label = L("Filament load time");
    def->tooltip = L(
        "Time for the printer firmware (or the Multi Material Unit 2.0) to load a new filament during a tool change (when executing the T code). This time is added to the total print time by the G-code time estimator.");
    def->sidetext = L("s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_ramming_parameters", coStrings);
    def->label = L("Ramming parameters");
    def->tooltip = L("This string is edited by RammingDialog and contains ramming specific parameters.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionStrings{
        "120 100 6.6 6.8 7.2 7.6 7.9 8.2 8.7 9.4 9.9 10.0|"
        " 0.05 6.6 0.45 6.8 0.95 7.8 1.45 8.3 1.95 9.7 2.45 10 2.95 7.6 3.45 7.6 3.95 7.6 4.45 7.6 4.95 7.6"});

    def = this->add("filament_unload_time", coFloats);
    def->label = L("Filament unload time");
    def->tooltip = L(
        "Time for the printer firmware (or the Multi Material Unit 2.0) to unload a filament during a tool change (when executing the T code). This time is added to the total print time by the G-code time estimator.");
    def->sidetext = L("s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_multitool_ramming", coBools);
    def->label = L("Enable ramming for multitool setups");
    def->tooltip = L(
        "Perform ramming when using multitool printer (i.e. when the 'Single Extruder Multimaterial' in Printer Settings is unchecked). "
        "When checked, a small amount of filament is rapidly extruded on the wipe tower just before the toolchange. "
        "This option is only used when the wipe tower is enabled.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("filament_multitool_ramming_volume", coFloats);
    def->label = L("Multitool ramming volume");
    def->tooltip = L("The volume to be rammed before the toolchange.");
    def->sidetext = L("mm³");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{10.});

    def = this->add("filament_multitool_ramming_flow", coFloats);
    def->label = L("Multitool ramming flow");
    def->tooltip = L("Flow used for ramming the filament before the toolchange.");
    def->sidetext = L("mm³/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{10.});

    def = this->add("filament_diameter", coFloats);
    def->label = L("Diameter");
    def->tooltip = L("Enter your filament diameter here. Good precision is required, so use a caliper "
                     "and do multiple measurements along the filament, then compute the average.");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{1.75});

    def = this->add("filament_density", coFloats);
    def->label = L("Density");
    def->tooltip = L("Enter your filament density here. This is only for statistical information. "
                     "A decent way is to weigh a known length of filament and compute the ratio "
                     "of the length to volume. Better is to calculate the volume directly through displacement.");
    def->sidetext = L("g/cm³");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_type", coStrings);
    def->label = L("Filament type");
    def->tooltip = L("The filament material type for use in custom G-codes.");
    def->gui_flags = "show_value";
    def->set_enum_values(ConfigOptionDef::GUIType::select_open,
                         {"ABS",     "ABS-CF", "ABS-GF", "ASA",       "BVOH",    "CHOCOLATE", "COPA",    "CPE",
                          "EDGE",    "FLEX",   "GLAZE",  "HIPS",      "HTPLA",   "IGLIDUR",   "METAL",   "NGEN",
                          "NONE",    "PA",     "PA-CF",  "PA-GF",     "PA11-CF", "PA12",      "PA12-CF", "PA12-GF",
                          "PAHT-CF", "PC",     "PC-ABS", "PC-ABS-FR", "PC-CF",   "PCTG",      "PEBA",    "PEEK",
                          "PEI",     "PET",    "PET-CF", "PETG",      "PETG-CF", "PLA",       "PLA+",    "PLA-CF",
                          "PP",      "PPE-PS", "PVA",    "PVB",       "PVDF"});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings{"PLA"});

    def = this->add("filament_soluble", coBools);
    def->label = L("Soluble material");
    def->tooltip = L("Soluble material is most likely used for a soluble support.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("filament_abrasive", coBools);
    def->label = L("Abrasive material");
    def->tooltip = L("This material is abrasive and needs a nozzle marked Hardened in the nozzle editor. preFlight "
                     "warns when it is loaded on a nozzle that isn't.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("filament_enable_pressure_advance", coBools);
    def->label = L("Enable pressure advance");
    def->tooltip = L("Enable automatic pressure advance command emission for this filament. "
                     "When enabled, the appropriate firmware command is inserted after the start "
                     "filament G-code using the value below.\n\n"
                     "RepRapFirmware: M572 D<extruder> S<value>\n"
                     "Klipper: SET_PRESSURE_ADVANCE ADVANCE=<value>\n"
                     "Marlin: M900 K<value>");
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("filament_pressure_advance", coFloats);
    def->label = L("Pressure advance");
    def->tooltip = L("Pressure advance value for this filament. "
                     "Higher values compensate for more flexible filament or longer Bowden tubes. "
                     "Typical values range from 0.01 to 0.15 for direct drive and 0.3 to 1.0 for Bowden.");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{0.});

    // The second pressure advance pair: with its flag on, it takes the place of the pair above on an
    // extruder whose installed nozzle is high flow
    def = this->add("filament_enable_pressure_advance_high_flow", coBools);
    def->label = L("Enable high flow pressure advance");
    def->tooltip = L("Enable automatic pressure advance command emission for this filament on an extruder "
                     "whose installed nozzle is high flow. "
                     "When enabled, the appropriate firmware command is inserted after the start "
                     "filament G-code using the high flow pressure advance value.\n\n"
                     "RepRapFirmware: M572 D<extruder> S<value>\n"
                     "Klipper: SET_PRESSURE_ADVANCE ADVANCE=<value>\n"
                     "Marlin: M900 K<value>");
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("filament_pressure_advance_high_flow", coFloats);
    def->label = L("High flow pressure advance");
    def->tooltip = L("Pressure advance value used on an extruder whose installed nozzle is high flow, "
                     "emitted when Enable high flow pressure advance is on.");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_cost", coFloats);
    def->label = L("Cost");
    def->tooltip = L("Enter your filament cost per kg here. This is only for statistical information.");
    def->sidetext = L("money/kg");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_spool_weight", coFloats);
    def->label = L("Spool weight");
    def->tooltip = L(
        "Enter weight of the empty filament spool. "
        "One may weigh a partially consumed filament spool before printing and one may compare the measured weight "
        "with the calculated weight of the filament with the spool to find out whether the amount "
        "of filament on the spool is sufficient to finish the print.");
    def->sidetext = L("g");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("filament_settings_id", coStrings);
    def->set_default_value(new ConfigOptionStrings{""});
    def->cli = ConfigOptionDef::nocli;

    def = this->add("filament_vendor", coString);
    def->set_default_value(new ConfigOptionString(L("(Unknown)")));
    def->cli = ConfigOptionDef::nocli;

    def = this->add("filament_shrinkage_compensation_x", coPercents);
    def->label = L("Shrinkage compensation X");
    def->tooltip = L("Enter your filament shrinkage percentage for the X axis here to apply scaling of the object to "
                     "compensate for shrinkage in the X axis. For example, if you measured 99mm instead of 100mm, "
                     "enter 1%.");
    def->sidetext = L("%");
    def->mode = comAdvanced;
    def->min = -10.;
    def->max = 10.;
    def->set_default_value(new ConfigOptionPercents{0});

    def = this->add("filament_shrinkage_compensation_y", coPercents);
    def->label = L("Shrinkage compensation Y");
    def->tooltip = L("Enter your filament shrinkage percentage for the Y axis here to apply scaling of the object to "
                     "compensate for shrinkage in the Y axis. For example, if you measured 99mm instead of 100mm, "
                     "enter 1%.");
    def->sidetext = L("%");
    def->mode = comAdvanced;
    def->min = -10.;
    def->max = 10.;
    def->set_default_value(new ConfigOptionPercents{0});

    // Legacy combined XY shrinkage key: its value is read into the X and Y keys, it is never stored or saved.
    def = this->add("filament_shrinkage_compensation_xy", coPercents);
    def->shortcut.push_back("filament_shrinkage_compensation_x");
    def->shortcut.push_back("filament_shrinkage_compensation_y");
    def->cli = ConfigOptionDef::nocli;

    def = this->add("filament_shrinkage_compensation_z", coPercents);
    def->label = L("Shrinkage compensation Z");
    def->tooltip = L("Enter your filament shrinkage percentages for the Z axis here to apply scaling of the object to "
                     "compensate for shrinkage in the Z axis. For example, if you measured 99mm instead of 100mm, "
                     "enter 1%.");
    def->sidetext = L("%");
    def->mode = comAdvanced;
    def->min = -10.;
    def->max = 10.;
    def->set_default_value(new ConfigOptionPercents{0.});

    def = this->add("fill_angle", coFloat);
    def->label = L("Fill angle");
    def->category = L("Infill");
    def->tooltip = L("Default base angle for infill orientation. Cross-hatching will be applied to this. "
                     "Bridges will be infilled using the best direction preFlight can detect, so this setting "
                     "does not affect them.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 360;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(45));

    def = this->add("fill_density", coPercent);
    def->gui_flags = "show_value";
    def->label = L("Sparse fill density");
    def->category = L("Infill");
    def->tooltip = L("Density of sparse infill, expressed in the range 0% - 100%.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->set_enum_values(ConfigOptionDef::GUIType::f_enum_open,
                         std::initializer_list<std::pair<std::string_view, std::string_view>>{{"0", "0%"},
                                                                                              {"5", "5%"},
                                                                                              {"10", "10%"},
                                                                                              {"15", "15%"},
                                                                                              {"20", "20%"},
                                                                                              {"25", "25%"},
                                                                                              {"30", "30%"},
                                                                                              {"40", "40%"},
                                                                                              {"50", "50%"},
                                                                                              {"60", "60%"},
                                                                                              {"70", "70%"},
                                                                                              {"80", "80%"},
                                                                                              {"90", "90%"},
                                                                                              {"100", "100%"}});
    def->set_default_value(new ConfigOptionPercent(20));

    def = this->add("fill_pattern", coEnum);
    def->label = L("Sparse fill pattern");
    def->category = L("Infill");
    def->tooltip = L("Fill pattern for sparse infill.");
    def->set_enum<InfillPattern>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"rectilinear", L("Rectilinear")},
        {"alignedrectilinear", L("Aligned Rectilinear")},
        {"grid", L("Grid")},
        {"triangles", L("Triangles")},
        {"stars", L("Stars")},
        {"cubic", L("Cubic")},
        {"line", L("Line")},
        {"concentric", L("Concentric")},
        {"honeycomb", L("Honeycomb")},
        {"3dhoneycomb", L("3D Honeycomb")},
        {"gyroid", L("Gyroid")},
        {"hilbertcurve", L("Hilbert Curve")},
        {"archimedeanchords", L("Archimedean Chords")},
        {"octagramspiral", L("Octagram Spiral")},
        {"adaptivecubic", L("Adaptive Cubic")},
        {"supportcubic", L("Support Cubic")},
        {"lightning", L("Lightning")},
        {"zigzag", L("Zig Zag")}});
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipStars));

    def = this->add("solid_fill_pattern", coEnum);
    def->label = L("Solid fill pattern");
    def->category = L("Infill");
    def->tooltip = L(
        "Fill pattern for solid infill (internal solid layers and vertical shells). Does not affect bridges.");
    // Use same enum values as top_fill_pattern (solid-appropriate patterns only)
    def->set_enum<InfillPattern>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"rectilinear", L("Rectilinear")},
        {"monotonic", L("Monotonic")},
        {"monotoniclines", L("Monotonic Lines")},
        {"alignedrectilinear", L("Aligned Rectilinear")},
        {"alignedmonotonic", L("Aligned Monotonic")},
        {"concentric", L("Concentric")},
        {"hilbertcurve", L("Hilbert Curve")},
        {"archimedeanchords", L("Archimedean Chords")},
        {"octagramspiral", L("Octagram Spiral")}});
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipRectilinear));

    def = this->add("first_layer_acceleration", coFloat);
    def->label = L("First layer");
    def->tooltip = L("This is the acceleration your printer will use for first layer. Set zero "
                     "to disable acceleration control for first layer.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("first_layer_acceleration_over_raft", coFloat);
    def->label = L("First object layer over raft interface");
    def->tooltip = L(
        "This is the acceleration your printer will use for first layer of object above raft interface. Set zero "
        "to disable acceleration control for first layer of object above raft interface.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("first_layer_bed_temperature", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer build plate temperature");
    def->tooltip = L("Heated build plate temperature for the first layer. Set this to zero to disable "
                     "build plate temperature control commands in the output.");
    def->sidetext = L("°C");
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("first_layer_extrusion_width", coFloatOrPercent);
    def->label = L("First layer");
    def->category = L("Extrusion Width");
    def->tooltip = L("Set this to a non-zero value to set a manual extrusion width for first layer. "
                     "You can use this to force fatter extrudates for better adhesion. If expressed "
                     "as percentage (for example 120%) it will be computed over nozzle diameter or layer height, "
                     "depending on the 'Percentages relative to nozzle size' setting. "
                     "If set to zero, it will use the default extrusion width.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("first_layer_height", coFloatOrPercent);
    def->label = L("First layer height");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("When printing with very low layer heights, you might still want to print a thicker "
                     "bottom layer to improve adhesion and tolerance for non perfect build plates.");
    def->sidetext = L("mm");
    def->min = 0;
    def->ratio_over = "layer_height";
    def->set_default_value(new ConfigOptionFloatOrPercent(0.35, false));

    def = this->add("first_layer_speed", coFloatOrPercent);
    def->label = L("First layer speed");
    def->tooltip = L("Speed limit for every feature type on the first layer, except solid infill when First layer "
                     "solid infill speed is set. As an absolute value in mm/s, nothing prints faster than this, "
                     "while features already set lower (small perimeters, gap fill, skirt and brim, supports) "
                     "keep their own speed. As a percentage (for example: 40%) it scales each feature's own "
                     "speed. Set to 0 for no limit.");
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->max_literal = 20;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(30, false));

    def = this->add("first_layer_infill_speed", coFloatOrPercent);
    def->label = L("First layer solid infill speed");
    def->tooltip = L("Speed limit for solid infill on the first layer. As an absolute value in mm/s, first layer "
                     "solid infill never prints faster than this. As a percentage (for example: 40%) it is a "
                     "percentage of the solid infill speed. Set to 0 to fall back to the First layer speed limit.");
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("first_layer_travel_speed", coFloatOrPercent);
    def->label = L("First layer travel speed");
    def->tooltip = L("If set to a non-zero value, this speed will be used for travel moves on the first layer. "
                     "If expressed as a percentage, it will be calculated over the travel speed. "
                     "Set to 0 to use the normal travel speed on the first layer.");
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("first_layer_speed_over_raft", coFloatOrPercent);
    def->label = L("Speed of object first layer over raft interface");
    def->tooltip = L("Speed limit for the first object layer above the raft interface. As an absolute value in "
                     "mm/s, nothing on that layer prints faster than this, while features already set lower keep "
                     "their own speed. As a percentage (for example: 40%) it scales each feature's own speed. "
                     "Set to 0 for no limit.");
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(30, false));

    def = this->add("first_layer_temperature", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer nozzle temperature");
    def->tooltip = L("Nozzle temperature for the first layer. If you want to control temperature manually "
                     "during print, set this to zero to disable temperature control commands in the output G-code.");
    def->sidetext = L("°C");
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts{200});

    def = this->add("full_fan_speed_layer", coInts);
    def->label = L("Full fan speed at layer");
    def->tooltip = L(
        "Fan speed will be ramped up linearly from zero at layer \"disable_fan_first_layers\" "
        "to maximum at layer \"full_fan_speed_layer\". "
        "\"full_fan_speed_layer\" will be ignored if lower than \"disable_fan_first_layers\", in which case "
        "the fan will be running at maximum allowed speed at layer \"disable_fan_first_layers\" + 1.");
    def->min = 0;
    def->max = 1000;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("fuzzy_skin", coEnum);
    def->label = L("Fuzzy skin (global)");
    def->category = L("Fuzzy skin");
    def->tooltip = L("Applies fuzzy skin to ALL surfaces of the model. "
                     "Set to 'None' if you only want fuzzy skin on painted areas.");
    def->set_enum<FuzzySkinType>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"none", L("None")},
        // No holes options
        {"external", L("External perimeters (no holes)")},
        {"external_plus1", L("External perimeters +1 (no holes)")},
        {"external_plus2", L("External perimeters +2 (no holes)")},
        {"external_plus3", L("External perimeters +3 (no holes)")},
        {"all", L("All perimeters (no holes)")},
        // With holes options
        {"external_with_holes", L("External perimeters (incl holes)")},
        {"external_plus1_holes", L("External perimeters +1 (incl holes)")},
        {"external_plus2_holes", L("External perimeters +2 (incl holes)")},
        {"external_plus3_holes", L("External perimeters +3 (incl holes)")},
        {"allwalls", L("All perimeters (incl holes)")}});
    def->mode = comSimple;
    def->width = 20;
    def->set_default_value(new ConfigOptionEnum<FuzzySkinType>(FuzzySkinType::None));

    def = this->add("fuzzy_skin_thickness", coFloat);
    def->label = L("Fuzzy skin thickness");
    def->category = L("Fuzzy skin");
    def->tooltip = L("The maximum distance that each skin point can be offset (both ways), "
                     "measured perpendicular to the perimeter wall.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.3));

    def = this->add("fuzzy_skin_point_dist", coFloat);
    def->label = L("Fuzzy skin point distance");
    def->category = L("Fuzzy skin");
    def->tooltip = L(
        "Perimeters will be split into multiple segments by inserting Fuzzy skin points. "
        "Lowering the Fuzzy skin point distance will increase the number of randomly offset points on the perimeter wall.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.8));

    def = this->add("fuzzy_skin_first_layer", coBool);
    def->label = L("Fuzzy skin on bottom layer");
    def->category = L("Fuzzy skin");
    def->tooltip = L("When enabled, fuzzy skin is applied to all layers including the first layer (layer 0). "
                     "When disabled, fuzzy skin is skipped on the first layer, giving a smooth bottom surface "
                     "for better build plate adhesion while maintaining the fuzzy texture on all other layers.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("fuzzy_skin_noise_type", coEnum);
    def->label = L("Noise type");
    def->category = L("Fuzzy skin");
    def->tooltip = L("Type of noise algorithm to use for fuzzy skin displacement. "
                     "Classic uses random noise (original behavior). "
                     "Perlin and Billow create spatially coherent textures. "
                     "Ridged creates sharp, jagged features. "
                     "Voronoi creates cell-based patchwork patterns.");
    def->set_enum<FuzzySkinNoiseType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"classic", L("Classic (Random)")},
                                                                             {"perlin", L("Perlin")},
                                                                             {"billow", L("Billow")},
                                                                             {"ridgedmulti", L("Ridged Multifractal")},
                                                                             {"voronoi", L("Voronoi")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<FuzzySkinNoiseType>(FuzzySkinNoiseType::Classic));

    def = this->add("fuzzy_skin_mode", coEnum);
    def->label = L("Fuzzy skin mode");
    def->category = L("Fuzzy skin");
    def->tooltip = L("How fuzzy skin effect is applied. "
                     "Displacement offsets the path perpendicular to the surface. "
                     "Extrusion varies the extrusion width instead. "
                     "Combined uses both displacement and extrusion variation.");
    def->set_enum<FuzzySkinMode>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"displacement", L("Displacement")}, {"extrusion", L("Extrusion")}, {"combined", L("Combined")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<FuzzySkinMode>(FuzzySkinMode::Displacement));

    def = this->add("fuzzy_skin_scale", coFloat);
    def->label = L("Feature size");
    def->category = L("Fuzzy skin");
    def->tooltip = L("The base size of coherent noise features in mm. "
                     "Higher values create larger texture features. "
                     "Only applies to Perlin, Billow, Ridged, and Voronoi noise types.");
    def->sidetext = L("mm");
    def->min = 0.1f;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(3.0));

    def = this->add("fuzzy_skin_octaves", coInt);
    def->label = L("Noise octaves");
    def->category = L("Fuzzy skin");
    def->tooltip = L("Number of noise instances with decreasing feature size that are summed together. "
                     "More octaves add finer detail but increase computation time. "
                     "Only applies to Perlin, Billow, and Ridged noise types.");
    def->min = 1;
    def->max = 10;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInt(4));

    def = this->add("fuzzy_skin_persistence", coFloat);
    def->label = L("Noise persistence");
    def->category = L("Fuzzy skin");
    def->tooltip = L("Controls how quickly the amplitude decreases for each successive octave. "
                     "Lower values result in smoother noise, higher values preserve more fine detail. "
                     "Only applies to Perlin and Billow noise types.");
    def->min = 0.0;
    def->max = 1.0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.5));

    def = this->add("fuzzy_skin_point_placement", coEnum);
    def->label = L("Point placement");
    def->category = L("Fuzzy skin");
    def->tooltip = L(
        "Algorithm used for placing fuzzy skin points along perimeters.\n\n"
        "• Standard: Original algorithm, faster but may cut corners at larger point distances.\n"
        "• Shape-following: Preserves corner vertices for better accuracy, especially at larger point distances.");
    def->set_enum<FuzzySkinPointPlacement>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"standard", L("Standard")},
                                                                             {"shapefollowing", L("Shape-following")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<FuzzySkinPointPlacement>(FuzzySkinPointPlacement::Standard));

    def = this->add("fuzzy_skin_painted_perimeters", coEnum);
    def->label = L("Painted fuzzy skin");
    def->category = L("Fuzzy skin");
    def->tooltip = L("Controls which perimeters are affected in PAINTED fuzzy skin areas. "
                     "This setting only applies when using the paint-on fuzzy skin tool.\n\n"
                     "• External perimeters: Only the outermost perimeter (perimeter 0).\n"
                     "• External perimeters +1: External plus 1 inner perimeter (perimeters 0-1).\n"
                     "• External perimeters +2: External plus 2 inner perimeters (perimeters 0-2).\n"
                     "• External perimeters +3: External plus 3 inner perimeters (perimeters 0-3).\n"
                     "• All perimeters: All perimeters regardless of depth.");
    def->set_enum<FuzzySkinPaintedPerimeters>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"external", L("External perimeters")},
        {"external+1", L("External perimeters +1")},
        {"external+2", L("External perimeters +2")},
        {"external+3", L("External perimeters +3")},
        {"all", L("All perimeters")}});
    def->mode = comAdvanced;
    def->width = 20;
    def->set_default_value(new ConfigOptionEnum<FuzzySkinPaintedPerimeters>(FuzzySkinPaintedPerimeters::External));

    def = this->add("fuzzy_skin_on_top", coBool);
    def->label = L("Fuzzy skin on top surfaces");
    def->category = L("Fuzzy skin");
    def->tooltip = L(
        "When enabled, fuzzy skin is applied to all painted areas including top surfaces visible from above. "
        "When disabled, fuzzy skin is skipped on perimeters that are visible from the top of the print, "
        "giving a smooth finish on top layers while maintaining the fuzzy texture on vertical walls.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("fuzzy_skin_visibility_detection", coEnum);
    def->label = L("Visibility detection");
    def->category = L("Fuzzy skin");
    def->tooltip = L("Controls the sampling interval used to detect visibility boundaries on perimeters. "
                     "When 'Fuzzy skin on top/bottom surfaces' is disabled, the slicer samples along each perimeter "
                     "to find where visibility changes (e.g., where a wall meets an internal shelf).\n\n"
                     "• Precise (1mm): Highest accuracy, checks every 1mm. Best quality at boundaries.\n"
                     "• Standard (2mm): Good balance of accuracy and speed.\n"
                     "• Relaxed (4mm): Faster slicing, minor boundary imprecision.\n"
                     "• Minimal (8mm): Fastest slicing, noticeable imprecision at boundaries.\n\n"
                     "Lower values increase slicing time but improve accuracy at visibility boundaries.");
    def->set_enum<FuzzySkinVisibilityDetection>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"precise", L("Precise")}, {"standard", L("Standard")}, {"relaxed", L("Relaxed")}, {"minimal", L("Minimal")}});
    def->mode = comAdvanced;
    def->set_default_value(
        new ConfigOptionEnum<FuzzySkinVisibilityDetection>(FuzzySkinVisibilityDetection::fsvdStandard));

    def = this->add("perimeter_compression", coEnum);
    def->label = L("Perimeter compression");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Controls how narrow a center perimeter can be when Athena fills tight wall sections. "
                     "When full-count perimeters don't quite fit, Athena can squeeze a narrower center "
                     "bead into the remaining space. This setting determines how thin that center bead "
                     "is allowed to be. More aggressive compression fills more gaps but produces thinner beads. "
                     "This setting only applies to the Athena perimeter generator.\n\n"
                     "• Minimal: Center beads can narrow to 75% of perimeter width\n"
                     "• Moderate: Center beads can narrow to 50% of perimeter width\n"
                     "• Aggressive: Center beads can narrow to 25% of perimeter width\n\n"
                     "The floor is always 33% of nozzle diameter to ensure printability.");
    def->set_enum<PerimeterCompression>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"minimal", L("Minimal")}, {"moderate", L("Moderate")}, {"aggressive", L("Aggressive")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<PerimeterCompression>(pcAggressive));

    def = this->add("max_perimeter_width", coPercent);
    def->label = L("Maximum width");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Bead width ceiling for Athena-generated walls and fills, as a percentage of the "
                     "nozzle diameter. When a wall is too wide for one bead, Athena stretches a single "
                     "bead up to this limit and splits into two beads beyond it. Lower values split "
                     "sooner; higher values allow wider single beads. The ceiling never reduces walls "
                     "below the configured extrusion widths.");
    def->sidetext = L("%");
    def->min = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(150));

    def = this->add("thin_wall_precision", coEnum);
    def->label = L("Thin wall width precision");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Controls the rounding precision for thin wall extrusion widths. "
                     "Athena measures the actual wall thickness and snaps it to a grid to reduce noise.\n\n"
                     "Finer values (0.001mm) track tapered geometry more smoothly but may produce "
                     "visible width variation on constant-thickness walls.\n\n"
                     "Coarser values (0.1mm) produce consistent widths on uniform walls but "
                     "step more coarsely on tapered geometry.\n\n"
                     "This setting only applies to the Athena perimeter generator.");
    def->set_enum<ThinWallPrecision>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"0.001", L("0.001 mm")},
                                                                             {"0.005", L("0.005 mm")},
                                                                             {"0.01", L("0.01 mm")},
                                                                             {"0.05", L("0.05 mm")},
                                                                             {"0.1", L("0.1 mm")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<ThinWallPrecision>(twp01));

    def = this->add("gcode_comments", coBool);
    def->label = L("Verbose G-code");
    def->tooltip = L("Adds a comment to each line of G-code that explains what it does. If you print from an SD card, "
                     "this option could make your firmware slow down due to the larger file size.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(0));

    def = this->add("gcode_flavor", coEnum);
    def->label = L("G-code flavor");
    def->tooltip = L("Some G/M-code commands, including temperature control and others, are not universal. "
                     "Set this option to your printer's firmware to get a compatible output. "
                     "The \"No extrusion\" flavor prevents preFlight from exporting any extrusion value at all.");
    def->set_enum<GCodeFlavor>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"rapid", "oozeBot Rapid"},
                                                                             {"reprapfirmware", "RepRapFirmware"},
                                                                             {"klipper", "Klipper"},
                                                                             {"marlin2", "Marlin 2"},
                                                                             {"marlin", "Marlin (legacy)"},
                                                                             {"reprap", "RepRap/Sprinter"},
                                                                             {"repetier", "Repetier"},
                                                                             {"teacup", "Teacup"},
                                                                             {"makerware", "MakerWare (MakerBot)"},
                                                                             {"sailfish", "Sailfish (MakerBot)"},
                                                                             {"mach3", "Mach3/LinuxCNC"},
                                                                             {"machinekit", "Machinekit"},
                                                                             {"smoothie", "Smoothie"},
                                                                             {"no-extrusion", L("No extrusion")}});
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionEnum<GCodeFlavor>(gcfRapid));

    def = this->add("gcode_label_objects", coEnum);
    def->label = L("Label objects");
    def->tooltip = L(
        "Selects whether labels should be exported at object boundaries and in what format.\n"
        "OctoPrint = comments to be consumed by OctoPrint CancelObject plugin.\n"
        "Firmware = firmware specific G-code (it will be chosen based on firmware flavor and it can end up to be empty).\n\n"
        "This settings is NOT compatible with Single Extruder Multi Material setup and Wipe into Object / Wipe into Infill.");

    def->set_enum<LabelObjectsStyle>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"disabled", L("Disabled")}, {"octoprint", L("OctoPrint comments")}, {"firmware", L("Firmware-specific")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<LabelObjectsStyle>(LabelObjectsStyle::Disabled));

    def = this->add("gcode_substitutions", coStrings);
    def->label = L("G-code substitutions");
    def->tooltip = L("Find / replace patterns in G-code lines and substitute them.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("high_current_on_filament_swap", coBool);
    def->label = L("High extruder current on filament swap");
    def->tooltip = L("It may be beneficial to increase the extruder motor current during the filament exchange"
                     " sequence to allow for rapid ramming feed rates and to overcome resistance when loading"
                     " a filament with an ugly shaped tip.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(0));

    def = this->add("infill_acceleration", coFloat);
    def->label = L("Infill");
    def->tooltip = L("This is the acceleration your printer will use for infill. Set zero to disable "
                     "acceleration control for infill.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("solid_infill_acceleration", coFloat);
    def->label = L("Solid infill");
    def->tooltip = L("This is the acceleration your printer will use for solid infill. Set zero to use "
                     "the value for infill.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("top_solid_infill_acceleration", coFloat);
    def->label = L("Top solid infill");
    def->tooltip = L("This is the acceleration your printer will use for top solid infill. Set zero to use "
                     "the value for solid infill.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("wipe_tower_acceleration", coFloat);
    def->label = L("Wipe tower");
    def->tooltip = L("This is the acceleration your printer will use for wipe tower. Set zero to disable "
                     "acceleration control for the wipe tower.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("travel_acceleration", coFloat);
    def->label = L("Travel");
    def->tooltip = L("This is the acceleration your printer will use for travel moves. Set zero to disable "
                     "acceleration control for travel.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("travel_short_distance_acceleration", coFloat);
    def->label = L("Travel short distance acceleration");
    def->tooltip = L("Acceleration used for short travel moves to an external perimeter. A travel is short when it is "
                     "shorter than Minimum travel after retraction.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("infill_every_layers", coInt);
    def->label = L("Combine infill every");
    def->category = L("Infill");
    def->tooltip = L("This feature allows to combine infill and speed up your print by extruding thicker "
                     "infill layers while preserving thin perimeters, thus accuracy. "
                     "Note: Combined layer height cannot exceed the nozzle diameter (e.g., with a 0.4mm nozzle and "
                     "0.2mm layer height, you can combine up to 2 layers).");
    def->sidetext = L("layers");
    def->full_label = L("Combine infill every n layers");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    auto def_infill_anchor_min = def = this->add("infill_anchor", coFloatOrPercent);
    def->label = L("Length of the infill anchor");
    def->category = L("Advanced");
    def->tooltip = L(
        "Connect an infill line to an internal perimeter with a short segment of an additional perimeter. "
        "If expressed as percentage (example: 15%) it is calculated over infill extrusion width. "
        "preFlight tries to connect two close infill lines to a short perimeter segment. If no such perimeter segment "
        "shorter than Maximum length of the infill anchor is found, the infill line is connected to a perimeter segment "
        "at just one side and the length of the perimeter segment taken is limited to this parameter, but no longer "
        "than Maximum length of the infill anchor. "
        "Set this parameter to zero to disable anchoring perimeters connected to a single infill line.");
    def->sidetext = L("mm or %");
    def->ratio_over = "infill_extrusion_width";
    def->max_literal = 1000;
    def->set_enum_values(
        ConfigOptionDef::GUIType::f_enum_open,
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"0", L("0 (no open anchors)")},
                                                                             {"1", L("1 mm")},
                                                                             {"2", L("2 mm")},
                                                                             {"5", L("5 mm")},
                                                                             {"10", L("10 mm")},
                                                                             {"1000", L("1000 (unlimited)")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(600, true));

    def = this->add("infill_anchor_max", coFloatOrPercent);
    def->label = L("Maximum length of the infill anchor");
    def->category = def_infill_anchor_min->category;
    def->tooltip = L(
        "Connect an infill line to an internal perimeter with a short segment of an additional perimeter. "
        "If expressed as percentage (example: 15%) it is calculated over infill extrusion width. "
        "preFlight tries to connect two close infill lines to a short perimeter segment. If no such perimeter segment "
        "shorter than this parameter is found, the infill line is connected to a perimeter segment at just one side "
        "and the length of the perimeter segment taken is limited to Length of the infill anchor, but no longer than "
        "this parameter. "
        "Set this parameter to zero to disable anchoring.");
    def->sidetext = def_infill_anchor_min->sidetext;
    def->ratio_over = def_infill_anchor_min->ratio_over;
    def->max_literal = def_infill_anchor_min->max_literal;
    def->set_enum_values(
        ConfigOptionDef::GUIType::f_enum_open,
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"0", L("0 (not anchored)")},
                                                                             {"1", L("1 mm")},
                                                                             {"2", L("2 mm")},
                                                                             {"5", L("5 mm")},
                                                                             {"10", L("10 mm")},
                                                                             {"1000", L("1000 (unlimited)")}});
    def->mode = def_infill_anchor_min->mode;
    def->set_default_value(new ConfigOptionFloatOrPercent(50, false));

    def = this->add("infill_extruder", coInt);
    def->label = L("Infill extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing infill.");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("infill_extrusion_width", coFloatOrPercent);
    def->label = L("Infill");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to set a manual extrusion width for infill. "
        "If left zero, default extrusion width will be used if set, otherwise 1.125 x nozzle diameter will be used. "
        "You may want to use fatter extrudates to speed up the infill and make your parts stronger. "
        "If expressed as percentage (for example 90%) it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("infill_first", coBool);
    def->label = L("Infill before perimeters");
    def->tooltip = L("This option will switch the print order of perimeters and infill, making the latter first.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("external_perimeter_overlap", coFloatOrPercent);
    def->label = L("Ext. perimeter/perimeter overlap");
    def->category = L("Advanced");
    def->tooltip = L("Controls overlap between external perimeter and first inner perimeter. "
                     "Extruded beads have rounded edges that must overlap for proper bonding. "
                     "The default 10.73% is derived from the geometric constant (1 - π/4) / 2, "
                     "which accounts for the semicircular bead cross-section. The overlap amount "
                     "is calculated from layer height: at 10.73%, beads bond optimally; at 100%, "
                     "beads completely overlap. Requires at least 2 perimeters.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(10.73, true));

    def = this->add("perimeter_perimeter_overlap", coFloatOrPercent);
    def->label = L("Perimeter/perimeter overlap");
    def->category = L("Advanced");
    def->tooltip = L("Controls overlap between all internal perimeters. "
                     "Extruded beads have rounded edges that must overlap for proper bonding. "
                     "The default 10.73% is derived from the geometric constant (1 - π/4) / 2, "
                     "which accounts for the semicircular bead cross-section. The overlap amount "
                     "is calculated from layer height: at 10.73%, beads bond optimally; at 100%, "
                     "beads completely overlap. Requires at least 3 perimeters. Maximum 80%.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(10.73, true));

    def = this->add("infill_overlap", coFloatOrPercent);
    def->label = L("Infill/perimeters overlap");
    def->category = L("Advanced");
    def->tooltip = L("Controls overlap between infill and the innermost perimeter. "
                     "Extruded beads have rounded edges that must overlap for proper bonding. "
                     "The default 21.46% is derived from the geometric constant (1 - π/4), "
                     "which accounts for the semicircular bead cross-section. The overlap amount "
                     "is calculated from layer height. Higher values may cause over-extrusion artifacts.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(21.46, true));

    def = this->add("bridge_infill_overlap", coFloatOrPercent);
    def->label = L("Bridge infill overlap");
    def->category = L("Advanced");
    def->tooltip = L("Sets how much neighboring bridge infill lines overlap, as a percentage of their width. At 0% "
                     "the lines touch edge to edge, a positive value prints them closer together, and a negative "
                     "value leaves gaps between them. preFlight uses this as a target and adjusts the spacing on "
                     "each bridge, and the line width on a narrow one, so the lines fill the whole bridge from wall "
                     "to wall.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->min = -100;
    // Note: max_literal intentionally NOT set (uses default of 1) so UI prompts
    // "Do you mean X%?" for values > 1 or < -1, matching other overlap settings.
    // Actual clamping to -100% to 80% range happens in Fill.cpp.
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, true));

    def = this->add("bridge_infill_perimeter_overlap", coFloatOrPercent);
    def->label = L("Bridge infill/perimeters overlap");
    def->category = L("Advanced");
    def->tooltip = L("Sets how far bridge infill reaches into the innermost perimeter, as a percentage of that "
                     "perimeter's width. Infill/perimeters overlap sets the same for other infill. The default of "
                     "21.46% comes from the rounded shape of a bead (1 - π/4), so the edges overlap enough to bond. "
                     "At 0% the edges touch, and a negative value leaves a gap. To avoid widening the lines of a "
                     "narrow bridge, preFlight shortens their reach into the perimeter by up to half of this "
                     "overlap.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->min = -100;
    // Note: max_literal NOT set (uses default 1) for "Do you mean %?" prompt
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(21.46, true));

    def = this->add("infill_speed", coFloat);
    def->label = L("Infill");
    def->category = L("Speed");
    def->tooltip = L("Speed for printing the internal fill. Set to zero for auto.");
    def->sidetext = L("mm/s");
    def->aliases = {"print_feed_rate", "infill_feed_rate"};
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(80));

    def = this->add("inherits", coString);
    def->label = L("Inherits profile");
    def->tooltip = L("Name of the profile, from which this profile inherits.");
    def->full_width = true;
    def->height = 5;
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    // The following value is to be stored into the project file (AMF, 3MF, Config ...)
    // and it contains a sum of "inherits" values over the print and filament profiles.
    def = this->add("inherits_cummulative", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("interface_shells", coBool);
    def->label = L("Interface shells");
    def->tooltip = L("Force the generation of solid shells between adjacent materials/volumes. "
                     "Useful for multi-extruder prints with translucent materials or manual soluble "
                     "support material.");
    def->category = L("Layers and Perimeters");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("mmu_segmented_region_max_width", coFloat);
    def->label = L("Maximum width of a segmented region");
    def->tooltip = L("Maximum width of a segmented region. Zero disables this feature.");
    def->sidetext = L("mm (zero to disable)");
    def->min = 0;
    def->category = L("Advanced");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("mmu_segmented_region_interlocking_depth", coFloat);
    def->label = L("Interlocking depth of a segmented region");
    def->tooltip = L("Interlocking depth of a segmented region. It will be ignored if "
                     "\"mmu_segmented_region_max_width\" is zero or if \"mmu_segmented_region_interlocking_depth\""
                     "is bigger then \"mmu_segmented_region_max_width\". Zero disables this feature.");
    def->sidetext = L("mm (zero to disable)");
    def->min = 0;
    def->category = L("Advanced");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("ironing", coBool);
    def->label = L("Enable ironing");
    def->tooltip = L("Enable ironing of the top layers with the hot print head for smooth surface");
    def->category = L("Ironing");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("interlocking_beam", coBool);
    def->label = L("Use beam interlocking");
    def->tooltip = L(
        "Generate interlocking beam structure at the locations where different filaments touch. This improves the adhesion between filaments, especially models printed in different materials.");
    def->category = L("Advanced");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("interlocking_beam_width", coFloat);
    def->label = L("Interlocking beam width");
    def->tooltip = L("The width of the interlocking structure beams.");
    def->sidetext = L("mm");
    def->min = 0.1f;
    def->category = L("Advanced");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.8));

    def = this->add("interlocking_orientation", coFloat);
    def->label = L("Interlocking direction");
    def->tooltip = L("Orientation of interlocking beams.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 360;
    def->category = L("Advanced");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(22.5));

    def = this->add("interlocking_beam_layer_count", coInt);
    def->label = L("Interlocking beam layers");
    def->tooltip = L(
        "The height of the beams of the interlocking structure, measured in number of layers. Less layers is stronger, but more prone to defects.");
    def->min = 1;
    def->category = L("Advanced");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(2));

    def = this->add("interlocking_depth", coInt);
    def->label = L("Interlocking depth");
    def->tooltip = L(
        "The distance from the boundary between filaments to generate interlocking structure, measured in cells. Too few cells will result in poor adhesion.");
    def->min = 1;
    def->category = L("Advanced");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(2));

    def = this->add("interlocking_boundary_avoidance", coInt);
    def->label = L("Interlocking boundary avoidance");
    def->tooltip = L(
        "The distance from the outside of a model where interlocking structures will not be generated, measured in cells.");
    def->min = 0;
    def->category = L("Advanced");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(2));

    def = this->add("ironing_type", coEnum);
    def->label = L("Ironing Type");
    def->category = L("Ironing");
    def->tooltip = L("Ironing Type");
    def->set_enum<IroningType>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"top", L("All top surfaces")}, {"topmost", L("Topmost surface only")}, {"solid", L("All solid surfaces")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<IroningType>(IroningType::TopSurfaces));

    def = this->add("ironing_flowrate", coPercent);
    def->label = L("Flow rate");
    def->category = L("Ironing");
    def->tooltip = L("Percent of a flow rate relative to object's normal layer height.");
    def->sidetext = L("%");
    def->ratio_over = "layer_height";
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionPercent(15));

    def = this->add("ironing_spacing", coFloat);
    def->label = L("Spacing between ironing passes");
    def->category = L("Ironing");
    def->tooltip = L("Distance between ironing lines");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def = this->add("ironing_speed", coFloat);
    def->label = L("Speed");
    def->category = L("Ironing");
    def->tooltip = L("Speed for ironing top surfaces.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(15));

    def = this->add("layer_gcode", coString);
    def->label = L("After layer change G-code");
    def->tooltip = L("This custom code is inserted at every layer change, right after the Z move "
                     "and before the extruder moves to the first layer point. Note that you can use "
                     "placeholder variables for all preFlight settings as well as [layer_num] and [layer_z].");
    def->cli = "after-layer-gcode|layer-gcode";
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("remaining_times", coBool);
    def->label = L("Supports remaining times");
    def->tooltip = L("Emit M73 P[percent printed] R[remaining time in minutes] at 1 minute"
                     " intervals into the G-code to let the firmware show accurate remaining time."
                     " Some firmware (like Marlin) recognizes M73 for progress reporting."
                     " Also the i3 MK3 firmware supports M73 Qxx Sxx for the silent mode.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("silent_mode", coBool);
    def->label = L("Supports stealth mode");
    def->tooltip = L("The firmware supports stealth mode");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("binary_gcode", coBool);
    def->label = L("Supports binary G-code");
    def->tooltip = L(
        "Enable if the firmware supports the binary G-code format (bgcode). To generate .bgcode files, make sure "
        "binary G-code is also enabled in Configuration > Preferences > Other.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("machine_limits_usage", coEnum);
    def->label = L("How to apply limits");
    def->full_label = L("Purpose of Machine Limits");
    def->category = L("Machine limits");
    def->tooltip = L("How to apply the Machine Limits");
    def->set_enum<MachineLimitsUsage>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"emit_to_gcode", L("Emit to G-code")},
                                                                             {"time_estimate_only",
                                                                              L("Use for time estimate")},
                                                                             {"ignore", L("Ignore")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<MachineLimitsUsage>(MachineLimitsUsage::TimeEstimateOnly));

    {
        struct AxisDefault
        {
            std::string name;
            std::vector<double> max_feedrate;
            std::vector<double> max_acceleration;
            std::vector<double> max_jerk;
        };
        std::vector<AxisDefault> axes{// name, max_feedrate,  max_acceleration, max_jerk
                                      {"x", {500., 200.}, {9000., 1000.}, {10., 10.}},
                                      {"y", {500., 200.}, {9000., 1000.}, {10., 10.}},
                                      {"z", {12., 12.}, {500., 200.}, {0.2, 0.4}},
                                      {"e", {120., 120.}, {10000., 5000.}, {2.5, 2.5}}};
        for (const AxisDefault &axis : axes)
        {
            std::string axis_upper = boost::to_upper_copy<std::string>(axis.name);
            // Add the machine feedrate limits for XYZE axes. (M203)
            def = this->add("machine_max_feedrate_" + axis.name, coFloats);
            def->full_label = (boost::format("Maximum feedrate %1%") % axis_upper).str();
            (void) L("Maximum feedrate X");
            (void) L("Maximum feedrate Y");
            (void) L("Maximum feedrate Z");
            (void) L("Maximum feedrate E");
            def->category = L("Machine limits");
            def->tooltip = (boost::format("Maximum feedrate of the %1% axis") % axis_upper).str();
            (void) L("Maximum feedrate of the X axis");
            (void) L("Maximum feedrate of the Y axis");
            (void) L("Maximum feedrate of the Z axis");
            (void) L("Maximum feedrate of the E axis");
            def->sidetext = L("mm/s");
            def->min = 0;
            def->mode = comAdvanced;
            def->set_default_value(new ConfigOptionFloats(axis.max_feedrate));
            // Add the machine acceleration limits for XYZE axes (M201)
            def = this->add("machine_max_acceleration_" + axis.name, coFloats);
            def->full_label = (boost::format("Maximum acceleration %1%") % axis_upper).str();
            (void) L("Maximum acceleration X");
            (void) L("Maximum acceleration Y");
            (void) L("Maximum acceleration Z");
            (void) L("Maximum acceleration E");
            def->category = L("Machine limits");
            def->tooltip = (boost::format("Maximum acceleration of the %1% axis") % axis_upper).str();
            (void) L("Maximum acceleration of the X axis");
            (void) L("Maximum acceleration of the Y axis");
            (void) L("Maximum acceleration of the Z axis");
            (void) L("Maximum acceleration of the E axis");
            def->sidetext = L("mm/s²");
            def->min = 0;
            def->mode = comAdvanced;
            def->set_default_value(new ConfigOptionFloats(axis.max_acceleration));
            // Add the machine jerk limits for XYZE axes (M205)
            def = this->add("machine_max_jerk_" + axis.name, coFloats);
            def->full_label = (boost::format("Maximum jerk %1%") % axis_upper).str();
            (void) L("Maximum jerk X");
            (void) L("Maximum jerk Y");
            (void) L("Maximum jerk Z");
            (void) L("Maximum jerk E");
            def->category = L("Machine limits");
            def->tooltip = (boost::format("Maximum jerk of the %1% axis") % axis_upper).str();
            (void) L("Maximum jerk of the X axis");
            (void) L("Maximum jerk of the Y axis");
            (void) L("Maximum jerk of the Z axis");
            (void) L("Maximum jerk of the E axis");
            def->sidetext = L("mm/s");
            def->min = 0;
            def->mode = comAdvanced;
            def->set_default_value(new ConfigOptionFloats(axis.max_jerk));
        }
    }

    // M205 S... [mm/sec]
    def = this->add("machine_min_extruding_rate", coFloats);
    def->full_label = L("Minimum feedrate when extruding");
    def->category = L("Machine limits");
    def->tooltip = L("Minimum feedrate when extruding (M205 S)");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0., 0.});

    // M205 T... [mm/sec]
    def = this->add("machine_min_travel_rate", coFloats);
    def->full_label = L("Minimum travel feedrate");
    def->category = L("Machine limits");
    def->tooltip = L("Minimum travel feedrate (M205 T)");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0., 0.});

    // Junction deviation [mm] for Marlin 2.x firmware: read by the time estimate only, no M205 J is written
    def = this->add("machine_max_junction_deviation", coFloats);
    def->full_label = L("Junction deviation");
    def->category = L("Machine limits");
    def->tooltip = L("Junction deviation for Marlin 2.x firmware (M205 J).\n\n"
                     "When set to a value greater than 0, preFlight uses the junction deviation "
                     "algorithm instead of classic jerk for the time estimate. "
                     "preFlight does not write M205 J to the G-code, so the printer keeps its own setting.\n\n"
                     "Junction deviation provides more accurate cornering speed calculations by allowing "
                     "the toolhead to deviate from the ideal path by this distance at corners.\n\n"
                     "Typical values: 0.01 - 0.08 mm\n"
                     "Set to 0 to use classic jerk (M205 XYZE).");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0., 0.});

    // Each field holds a single M-code line from the user's config.g

    def = this->add("machine_rrf_m566", coString);
    def->label = L("M566 (Jerk)");
    def->category = L("Machine limits");
    def->tooltip = L("Enter your M566 command from config.g.\n\n"
                     "Sets jerk (instantaneous speed change) limits in mm/min.\n"
                     "The P parameter controls jerk policy:\n"
                     "  P0 (default): Jerk only between consecutive extrusion or travel moves\n"
                     "  P1: Marlin-like behavior (jerk between any moves)\n\n"
                     "Default: M566 X900 Y900 Z600 E300 P0");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("M566 X900 Y900 Z600 E300 P0"));

    def = this->add("machine_rrf_m201", coString);
    def->label = L("M201 (Max accel)");
    def->category = L("Machine limits");
    def->tooltip = L("Enter your M201 command from config.g.\n\n"
                     "Sets maximum acceleration per axis in mm/s\u00B2.\n\n"
                     "Default: M201 X1000 Y1000 Z200 E500");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("M201 X1000 Y1000 Z200 E500"));

    def = this->add("machine_rrf_m203", coString);
    def->label = L("M203 (Max speed)");
    def->category = L("Machine limits");
    def->tooltip = L("Enter your M203 command from config.g.\n\n"
                     "Sets maximum feedrate per axis in mm/min (NOT mm/sec!).\n\n"
                     "Default: M203 X6000 Y6000 Z1200 E6000");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("M203 X6000 Y6000 Z1200 E6000"));

    def = this->add("machine_rrf_m204", coString);
    def->label = L("M204 (Accel)");
    def->category = L("Machine limits");
    def->tooltip = L("Enter your M204 command from config.g (optional).\n\n"
                     "Sets print and travel acceleration in mm/s\u00B2.\n"
                     "  P = Print acceleration (with extrusion)\n"
                     "  T = Travel acceleration (without extrusion)\n\n"
                     "Optional - leave blank to let the M201 per-axis limits govern.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("machine_rrf_m207", coString);
    def->label = L("M207 (Retract)");
    def->category = L("Machine limits");
    def->tooltip = L("Enter your M207 command from config.g (optional).\n\n"
                     "Sets firmware retraction parameters:\n"
                     "  S = Retract length (mm)\n"
                     "  F = Retract feedrate (mm/min)\n"
                     "  T = Unretract feedrate (mm/min)\n"
                     "  Z = Z-lift during retract (mm)\n"
                     "  R = Extra unretract length (mm)\n\n"
                     "Optional - leave blank if not using firmware retraction (G10/G11).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    // Klipper printer.cfg fields
    def = this->add("machine_klipper_max_velocity", coFloat);
    def->label = L("Max velocity");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum velocity from your Klipper printer.cfg [printer] section.\n\n"
                     "This is the global velocity limit for all moves.\n\n"
                     "Can be changed mid-print with:\n"
                     "  SET_VELOCITY_LIMIT VELOCITY=<value>");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(300));

    def = this->add("machine_klipper_max_accel", coFloat);
    def->label = L("Max acceleration");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum acceleration from your Klipper printer.cfg [printer] section.\n\n"
                     "This is the global acceleration limit for all moves.\n\n"
                     "Can be changed mid-print with:\n"
                     "  SET_VELOCITY_LIMIT ACCEL=<value>\n"
                     "  M204 S<value>");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(3000));

    def = this->add("machine_klipper_square_corner_velocity", coFloat);
    def->label = L("Square corner velocity");
    def->category = L("Machine limits");
    def->tooltip = L("Square corner velocity from your Klipper printer.cfg [printer] section.\n\n"
                     "Controls how fast the toolhead moves through corners.\n"
                     "Higher values allow faster cornering but may cause ringing.\n"
                     "Klipper default is 5.0 mm/s.\n\n"
                     "Can be changed mid-print with:\n"
                     "  SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=<value>");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5.0));

    def = this->add("machine_klipper_minimum_cruise_ratio", coFloat);
    def->label = L("Minimum cruise ratio");
    def->category = L("Machine limits");
    def->tooltip = L("Minimum cruise ratio from your Klipper printer.cfg [printer] section.\n\n"
                     "On short moves, the printer maintains at least this fraction\n"
                     "of the requested speed instead of decelerating fully.\n"
                     "Klipper default is 0.5 (50% of nominal speed).\n\n"
                     "Can be changed mid-print with:\n"
                     "  SET_VELOCITY_LIMIT MINIMUM_CRUISE_RATIO=<value>");
    def->min = 0;
    def->max = 0.99f;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.5));

    def = this->add("machine_time_compensation", coPercent);
    def->label = L("Real-world compensation");
    def->category = L("Machine limits");
    def->tooltip = L("Adjusts time estimates to better match real-world print times.\n\n"
                     "Negative values increase the estimate (more conservative).\n"
                     "Positive values decrease the estimate (more aggressive).\n\n"
                     "Examples:\n"
                     "  0% = no adjustment (the default)\n"
                     "  -15% = the estimate 15% longer\n"
                     "  +10% = the estimate 10% shorter\n\n"
                     "Adjust based on how your actual prints compare to estimates.");
    def->sidetext = L("%");
    def->min = -50;
    def->max = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(0));

    // M204 P... [mm/sec^2]
    def = this->add("machine_max_acceleration_extruding", coFloats);
    def->full_label = L("Maximum acceleration when extruding");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum acceleration when extruding");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{1500., 1250.});

    // M204 R... [mm/sec^2]
    def = this->add("machine_max_acceleration_retracting", coFloats);
    def->full_label = L("Maximum acceleration when retracting");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum acceleration when retracting.\n\n"
                     "Not used for RepRapFirmware, which does not support it.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{1500., 1250.});

    // M204 T... [mm/sec^2]
    def = this->add("machine_max_acceleration_travel", coFloats);
    def->full_label = L("Maximum acceleration for travel moves");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum acceleration for travel moves.");
    def->sidetext = L("mm/s²");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{1500., 1250.});

    def = this->add("max_fan_speed", coInts);
    def->label = L("Auto max");
    def->tooltip = L("The fan speed automatic cooling reaches on the shortest layers; on a short layer the fan rises "
                     "from Min toward this value. Bridge infill, the overhang fan bands and manual fan controls are "
                     "not limited by it.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{100});

    def = this->add("max_layer_height", coFloats);
    def->label = L("Max");
    def->full_label = L("Max layer height");
    def->tooltip = L("This is the highest printable layer height for this extruder, used to cap "
                     "the variable layer height and support layer height. Maximum recommended layer height "
                     "is 75% of the extrusion width to achieve reasonable inter-layer adhesion. "
                     "If set to 0, layer height is limited to 75% of the nozzle diameter.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("auto_speed", coBool);
    def->label = L("Auto speed");
    def->tooltip = L("When enabled, print move speeds are automatically calculated from each filament's "
                     "max volumetric flow and capped at Max print speed. "
                     "Bridge and small perimeter speeds remain manual (set to 0 for auto speed). "
                     "Over-bridge set to 0 uses solid infill speed. "
                     "Gap fill set to 0 disables it.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("max_print_speed", coFloat);
    def->label = L("Max print speed");
    def->tooltip = L("The maximum speed for any print move when using auto speed, "
                     "or the fallback speed when individual speeds are set to 0.");
    def->sidetext = L("mm/s");
    def->min = 1;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(80));

    // Legacy alias - kept for preset compatibility and pre/post-processing scripts
    def = this->add("max_volumetric_speed", coFloat);
    def->label = L("Max volumetric flow");
    def->tooltip = L("Print-level cap on volumetric flow. When greater than zero, it clamps each "
                     "filament's Max volumetric flow if this value is lower, limiting auto speed "
                     "accordingly. Set to 0 to rely solely on the filament's Max volumetric flow.");
    def->sidetext = L("mm³/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    // Alias for max_volumetric_speed with the correct name
    def = this->add("max_volumetric_flow", coFloat);
    def->label = L("Max volumetric flow");
    def->tooltip = L("Print-level cap on volumetric flow. When greater than zero, it clamps each "
                     "filament's Max volumetric flow if this value is lower, limiting auto speed "
                     "accordingly. Set to 0 to rely solely on the filament's Max volumetric flow.");
    def->sidetext = L("mm³/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("max_volumetric_extrusion_rate_slope_positive", coFloat);
    def->label = L("Max volumetric slope positive");
    def->tooltip = L("This experimental setting is used to limit the speed of change in extrusion rate "
                     "for a transition from lower speed to higher speed. "
                     "A value of 1.8 mm³/s² ensures, that a change from the extrusion rate "
                     "of 1.8 mm³/s (0.45 mm extrusion width, 0.2 mm extrusion height, feedrate 20 mm/s) "
                     "to 5.4 mm³/s (feedrate 60 mm/s) will take at least 2 seconds.");
    def->sidetext = L("mm³/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("max_volumetric_extrusion_rate_slope_negative", coFloat);
    def->label = L("Max volumetric slope negative");
    def->tooltip = L("This experimental setting is used to limit the speed of change in extrusion rate "
                     "for a transition from higher speed to lower speed. "
                     "A value of 1.8 mm³/s² ensures, that a change from the extrusion rate "
                     "of 5.4 mm³/s (0.45 mm extrusion width, 0.2 mm extrusion height, feedrate 60 mm/s) "
                     "to 1.8 mm³/s (feedrate 20 mm/s) will take at least 2 seconds.");
    def->sidetext = L("mm³/s²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("min_fan_speed", coInts);
    def->label = L("Auto min");
    def->tooltip = L("The fan speed when the fan is kept always on, and the speed automatic cooling starts from on a "
                     "short layer.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{35});

    def = this->add("min_layer_height", coFloats);
    def->label = L("Min");
    def->full_label = L("Min layer height");
    def->tooltip = L("This is the lowest printable layer height for this extruder and limits "
                     "the resolution for variable layer height. Typical values are between 0.05 mm and 0.1 mm.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.07});

    def = this->add("min_print_speed", coFloats);
    def->label = L("Min print speed");
    def->tooltip = L("preFlight will not slow down below this speed.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{10.});

    def = this->add("min_skirt_length", coFloat);
    def->label = L("Minimal filament extrusion length");
    def->tooltip = L("Generate no less than the number of skirt loops required to consume "
                     "the specified amount of filament on the bottom layer. For multi-extruder machines, "
                     "this minimum applies to each extruder.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("notes", coString);
    def->label = L("Configuration notes");
    def->tooltip = L("You can put here your personal notes. This text will be added to the G-code "
                     "header comments.");
    def->multiline = true;
    def->full_width = true;
    def->height = 13;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("custom_parameters_print", coString);
    def->label = L("Custom print parameters");
    const std::string custom_parameter_tooltip_templ = L(
        "JSON-encoded string defining extra parameters, which can later be expanded in Custom G-code macro language. "
        "Each of the parameters is prepended by %1% prefix before it is passed into the parser. "
        "For example, defining '{\"my_key\": \"my_value\"}' allows to use '%1%_my_key'.\n\n"
        "The JSON must be single level (no arrays and objects). All value types are allowed, but nulls "
        "will be rejected by the parser.");
    def->tooltip = custom_parameter_tooltip_templ;
    def->multiline = true;
    def->full_width = true;
    def->height = 13;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    // One record per tuned nozzle in the grammar of the printer's nozzle list, so a nozzle keeps its whole identity
    def = this->add("print_nozzles", coStrings);
    def->label = L("Tuned for nozzle");
    def->tooltip = L("The nozzles this print profile was tuned on. Empty means any nozzle. Printing with a different "
                     "nozzle shows a warning but still slices.");
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("nozzle_diameter", coFloats);
    def->label = L("Nozzle diameter");
    def->tooltip = L("This is the diameter of your extruder nozzle (for example: 0.5, 0.35 etc.)");
    def->sidetext = L("mm");
    def->set_default_value(new ConfigOptionFloats{0.4});

    def = this->add("nozzles", coStrings);
    def->label = L("Nozzles");
    def->tooltip = L("The nozzles this printer has: a diameter, a high-flow flag, a hardened flag and an optional "
                     "identifier each, in the order of the nozzle editor.");
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("nozzle", coStrings);
    def->label = L("Nozzle");
    def->tooltip = L("The identifier of the nozzle installed on each extruder, empty for a nozzle without one. The "
                     "editor sets it with the extruder's nozzle diameter and flags.");
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("nozzle_hardened", coBools);
    def->label = L("Hardened nozzle");
    def->tooltip = L("Whether the nozzle installed on each extruder is marked hardened, safe for abrasive filament.");
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("nozzle_width_warning_min", coPercents);
    def->label = L("Width warning min");
    def->tooltip = L("Warn while editing when a configured extrusion width falls below this percentage of "
                     "the nozzle diameter. Generated beads such as gap fill and thin walls are narrower "
                     "by design and are not checked.");
    def->sidetext = L("%");
    def->min = 33;
    def->max = 500;
    def->set_default_value(new ConfigOptionPercents{60});

    def = this->add("nozzle_width_warning_max", coPercents);
    def->label = L("Width warning max");
    def->tooltip = L("Warn when an extrusion width exceeds this percentage of the nozzle diameter: "
                     "configured values are checked while editing, and generated wall and fill widths "
                     "are checked as they are produced while slicing. Support, skirt, brim and wipe "
                     "tower widths are not checked. Set it to the widest bead the nozzle can properly "
                     "iron down. Interlocking perimeters are exempt: their wide bonding beads are "
                     "intentional.");
    def->sidetext = L("%");
    def->min = 33;
    def->max = 500;
    def->set_default_value(new ConfigOptionPercents{150});

    // The hot end's limit per extruder; the validation warns of a filament above it
    def = this->add("nozzle_temperature_max", coInts);
    def->label = L("Maximum nozzle temperature");
    def->tooltip = L("Sets the maximum nozzle temperature for this extruder. Use the lower of your hot end's rating "
                     "and your firmware's own maximum. preFlight warns you when you slice with a filament set hotter "
                     "than this. Calibration tests that change the nozzle temperature require it. 0 means no maximum.");
    def->sidetext = L("°C");
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts{0});

    // A fact of each extruder's hardware; calibration tests read it to choose their default values
    def = this->add("extruder_type", coEnums);
    def->label = L("Extruder type");
    def->tooltip = L("Sets whether this extruder is direct drive or Bowden. Calibration tests use it to choose their "
                     "default values. It does not change your prints.");
    def->set_enum<ExtruderType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"direct", L("Direct drive")},
                                                                             {"bowden", L("Bowden")}});
    def->set_default_value(new ConfigOptionEnums<ExtruderType>{ExtruderType::DirectDrive});

    def = this->add("host_type", coEnum);
    def->label = L("Host Type");
    def->tooltip = L("preFlight can upload G-code files to a printer host. This field must contain "
                     "the kind of the host.");
    def->set_enum<PrintHostType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"rapid", "oozeBot Rapid"},
                                                                             {"duet", "Duet"},
                                                                             {"moonraker", "Klipper"},
                                                                             {"prusalink", "PrusaLink"},
                                                                             {"octoprint", "OctoPrint"},
                                                                             {"flashair", "FlashAir"},
                                                                             {"astrobox", "AstroBox"},
                                                                             {"repetier", "Repetier"},
                                                                             {"mks", "MKS"}});
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionEnum<PrintHostType>(htRapid));

    def = this->add("only_retract_when_crossing_perimeters", coBool);
    def->label = L("Only retract when crossing perimeters");
    def->tooltip = L("Disables retraction when the travel path does not exceed the upper layer's perimeters "
                     "(and thus any ooze will be probably invisible).");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("ooze_prevention", coBool);
    def->label = L("Enable");
    // TRN PrintSettings: Enable ooze prevention
    def->tooltip = L("This option will drop the temperature of the inactive extruders to prevent oozing.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("output_filename_format", coString);
    def->label = L("Output filename format");
    def->tooltip = L("You can use all configuration options as variables inside this template. "
                     "For example: [layer_height], [fill_density] etc. You can also use [timestamp], "
                     "[year], [month], [day], [hour], [minute], [second], [version], "
                     "[input_filename_base], [default_output_extension].");
    def->full_width = true;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString("[input_filename_base].gcode"));

    def = this->add("overhangs", coBool);
    def->label = L("Detect bridging perimeters");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Experimental option to adjust flow for overhangs (bridge flow will be used), "
                     "to apply bridge speed to them and enable fan.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("parking_pos_retraction", coFloat);
    def->label = L("Filament parking position");
    def->tooltip = L("Distance of the extruder tip from the position where the filament is parked "
                     "when unloaded. This should match the value in printer firmware.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(92.));

    def = this->add("extra_loading_move", coFloat);
    def->label = L("Extra loading distance");
    def->tooltip = L("When set to zero, the distance the filament is moved from parking position during load "
                     "is exactly the same as it was moved back during unload. When positive, it is loaded further, "
                     " if negative, the loading move is shorter than unloading.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(-2.));

    def = this->add("multimaterial_purging", coFloat);
    def->label = L("Purging volume");
    def->tooltip = L("Sets the purging volume on the wipe tower. Each filament can scale it with Purge volume "
                     "multiplier in Filament Settings. A project can override it with its own values.");
    def->sidetext = L("mm³");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(140.));

    def = this->add("perimeter_acceleration", coFloat);
    def->label = L("Perimeters");
    def->tooltip = L("This is the acceleration your printer will use for perimeters. "
                     "Set zero to disable acceleration control for perimeters.");
    def->sidetext = L("mm/s²");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("external_perimeter_acceleration", coFloat);
    def->label = L("External perimeters");
    def->tooltip = L("This is the acceleration your printer will use for external perimeters. "
                     "Set zero to use the value for perimeters.");
    def->sidetext = L("mm/s²");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("perimeter_extruder", coInt);
    def->label = L("Perimeter extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing perimeters and brim. First extruder is 1.");
    def->aliases = {"perimeters_extruder"};
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("perimeter_extrusion_width", coFloatOrPercent);
    def->label = L("Perimeters");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to set a manual extrusion width for perimeters. "
        "You may want to use thinner extrudates to get more accurate surfaces. "
        "If left zero, default extrusion width will be used if set, otherwise 1.125 x nozzle diameter will be used. "
        "If expressed as percentage (for example 200%) it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->aliases = {"perimeters_extrusion_width"};
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("perimeter_speed", coFloat);
    def->label = L("Perimeters");
    def->category = L("Speed");
    def->tooltip = L("Speed for perimeters (contours, aka vertical shells). Set to zero for auto.");
    def->sidetext = L("mm/s");
    def->aliases = {"perimeter_feed_rate"};
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(60));

    def = this->add("perimeters", coInt);
    def->label = L("Perimeters");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("This option sets the minimum number of perimeters to generate for each layer. "
                     "preFlight may add extra perimeter loops in areas where the wall is wider "
                     "than a single perimeter loop but too narrow for infill. "
                     "The Extra Perimeters option can also increase this number on sloping surfaces.");
    def->sidetext = L("(minimum)");
    def->aliases = {"perimeter_offsets"};
    def->min = 0;
    def->max = 10000;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("serpentine_enabled", coBool);
    def->label = L("Enable Serpentine");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Prints a region as a continuous serpentine extrusion: a single line that weaves back "
                     "and forth, inward from the walls. Without a depth limit it fills the whole cross-section, "
                     "replacing the region's perimeters and infill; with a depth limit it forms a band along "
                     "the walls and the interior is filled with normal infill.\n\n"
                     "Enabling this switches the perimeter generator to Athena and takes over the region's "
                     "perimeters and most related wall settings.\n\n"
                     "Best on simple, symmetric parts such as nuts, bolts, and knurled knobs; complex shapes "
                     "may slice poorly.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("serpentine_extrusion_width", coFloatOrPercent);
    def->label = L("Serpentine extrusion width");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Width of the serpentine extrusion. If expressed as percentage (for example 105%), "
                     "it will be computed over layer height. Set to 0 to use the external perimeter "
                     "extrusion width.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("serpentine_overlap", coFloatOrPercent);
    def->label = L("Serpentine overlap");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("How deeply neighboring serpentine beads bond into each other. Percent values are "
                     "computed over layer height, matching the Interlocking overlap semantics. Negative "
                     "values spread the beads apart instead, leaving a uniform gap between them that "
                     "lowers the effective density.\n\n"
                     "Default: 10.73% (safe starting point)");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->min = -500;
    def->max = 100;
    def->set_default_value(new ConfigOptionFloatOrPercent(10.73, true));

    def = this->add("serpentine_max_bead", coPercent);
    def->label = L("Serpentine maximum bead width");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Upper limit for bead widening, as a percent of the nozzle diameter. Where the "
                     "pattern opens up at depth, beads grow up to this width to fill the gap.");
    def->sidetext = L("%");
    def->min = 100;
    def->max = 250;
    def->set_default_value(new ConfigOptionPercent(150));

    def = this->add("serpentine_relaxed", coBool);
    def->label = L("Relaxed spacing");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Space the serpentine teeth apart instead of packing them tightly: the bead follows "
                     "the wall cleanly for the distance set below, then turns inward as a single solid rib "
                     "and returns to the wall, like spokes on a wheel. The spacing acts as a fill density "
                     "control while the part keeps one continuous bead and a single-bead wall.\n\n"
                     "Ribs stack vertically into continuous webs (the Ridges setting is ignored) and holes "
                     "print as plain single-bead loops. The interior stays mostly open, so this suits "
                     "open-top parts; solid top surfaces cannot bridge the cells. Overrides the depth "
                     "limit when both are enabled.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("serpentine_spacing", coFloat);
    def->label = L("Rib spacing");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Distance the bead follows the wall between ribs when Relaxed spacing is enabled. "
                     "Ribs march from the seam at exactly this spacing in both directions; the leftover "
                     "is absorbed by one wider or narrower cell on the far side, so rib columns stack "
                     "into unbroken vertical webs even on tapered parts. Smaller values pack more ribs "
                     "(denser fill); values below about two extrusion widths are floored to the classic "
                     "dense pitch.");
    def->sidetext = L("mm");
    def->min = 0.5;
    def->set_default_value(new ConfigOptionFloat(10));

    def = this->add("serpentine_outer_loop", coBool);
    def->label = L("Outer surface loop");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Wraps one continuous perimeter around the outside of the serpentine pattern and "
                     "moves the tooth-carrying wall just inside it, bonded to it. The tooth openings then "
                     "interrupt only the hidden inner wall, so the outer surface is a single uninterrupted "
                     "bead: the extrusion snakes out through one widened tooth, loops the whole object, and "
                     "snakes back in, leaving a single seam-like crossover. The pattern stacks aligned so "
                     "the seam forms one vertical column (the Ridges setting is ignored). Works at both "
                     "classic and relaxed spacing.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("serpentine_limit_depth", coBool);
    def->label = L("Limit Serpentine depth");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Restrict the serpentine pattern to a wall of the depth set below instead of filling "
                     "the whole region. The interior beyond that depth is filled normally (sparse infill, "
                     "solid top and bottom layers), exactly like the leftover area behind ordinary "
                     "perimeters. When disabled, the serpentine fills the entire region.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("serpentine_depth", coFloat);
    def->label = L("Serpentine depth");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Maximum depth the serpentine wall reaches inward from the surface when \"Limit "
                     "Serpentine depth\" is enabled. The interior beyond this depth is filled normally.\n\n"
                     "The smallest pattern that can close is two extrusion widths, so any smaller value is "
                     "raised to that minimum.");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(2.5));

    def = this->add("serpentine_solid_surfaces", coBool);
    def->label = L("Solid top/bottom surfaces");
    def->category = L("Layers and Perimeters");
    // TRN: Top and Bottom are the two settings under Horizontal shells, and Limit Serpentine depth is a setting's
    // label: use their translations
    def->tooltip = L("Prints the top and bottom faces as ordinary solid infill, two layers deep, instead of "
                     "serpentine. To keep the top or bottom serpentine, set Top or Bottom under Horizontal "
                     "shells to 0. Any other count gives the same two layers. Works only when Limit "
                     "Serpentine depth is off. A narrow band of serpentine stays around the edge of each "
                     "face, so the pattern on the sides is not broken.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("serpentine_ridges", coEnum);
    def->label = L("Serpentine ridges");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Controls how the external zigzag ridges stack from layer to layer.\n"
                     "• Aligned: ridges stack vertically into straight columns.\n"
                     "• Staggered: the pattern staggers half a tooth each layer, so every cap is bridged "
                     "by the layers above and below (brickwork).\n"
                     "• Random: the pattern lands at a random position on every layer.");
    def->set_enum<SerpentineRidges>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"aligned", L("Aligned")}, {"staggered", L("Staggered")}, {"random", L("Random")}});
    def->set_default_value(new ConfigOptionEnum<SerpentineRidges>(srStaggered));

    def = this->add("serpentine_aim", coEnum);
    def->label = L("Serpentine aim");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("How depth-limited Serpentine teeth are aimed. Convergent points every "
                     "tooth at the part center, giving a smooth radial fan (best for round parts "
                     "like bolts and nuts). Perpendicular points each tooth square to the wall "
                     "(best for curved or irregular parts). Only applies when depth limit is on.");
    def->set_enum<SerpentineAimType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"convergent", L("Convergent")},
                                                                             {"perpendicular", L("Perpendicular")}});
    def->set_default_value(new ConfigOptionEnum<SerpentineAimType>(satConvergent));

    def = this->add("interlock_perimeters_enabled", coBool);
    def->label = L("Enable interlocking perimeters");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Creates interlocking layers by varying spacing of innermost perimeters across layers. "
                     "When combined with over-extrusion, material compresses into gaps for enhanced layer bonding. "
                     "Expected strength increase: 10-15% with no additional material or time cost.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("interlock_perimeter_count", coInt);
    def->label = L("Interlocking perimeter count");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Number of interlocking perimeter shells at sparse infill boundaries. "
                     "These shells alternate overlap patterns between layers - each layer creates gaps "
                     "that the next layer fills, forming mechanical interlocking.");
    def->sidetext = L("perimeters");
    def->min = 3;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(5));

    def = this->add("interlock_regular_perimeters", coInt);
    def->label = L("Perimeters while interlocking");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Overrides the number of regular perimeters on layers where interlocking is active. "
                     "Layers near top/bottom surfaces (controlled by the solid layers settings) use the "
                     "normal perimeter count.\n\n"
                     "0 = use the normal Perimeters setting (no override)\n"
                     ">0 = use this many regular perimeters on interlocking layers\n\n"
                     "This allows thinner walls on interior layers while retaining interlocking strength.");
    def->sidetext = L("(0 = off)");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("interlock_solid_layers_top", coInt);
    def->label = L("Above");
    def->full_label = L("Solid layers above interlocking");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Number of solid layers between interlocking perimeters and a top surface. "
                     "Ensures the interlocking pattern is fully hidden inside the object.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("interlock_solid_layers_bottom", coInt);
    def->label = L("Below");
    def->full_label = L("Solid layers below interlocking");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Number of solid layers between interlocking perimeters and a bottom surface. "
                     "Ensures the interlocking pattern is fully hidden inside the object.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("interlock_perimeter_overlap", coFloatOrPercent);
    def->label = L("Interlocking overlap");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Controls the gap width between interlocking shells. Higher values narrow the "
                     "channels and compress more material into the interlocking pattern, resulting "
                     "in a stronger bond.\n\n"
                     "Default: 10.73% (safe starting point)\n\n"
                     "Start with a test print at 10.73% and increase gradually until over-extrusion "
                     "is reached, then dial it back to the last safe value.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->min = -50;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(10.73, true));

    def = this->add("interlocking_perimeter_extruder", coInt);
    def->label = L("Interlocking perimeter extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing interlocking perimeters. First extruder is 1.");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("interlock_flow_detection", coEnum);
    def->label = L("Interlocking flow detection");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Controls how precisely interlocking flow boundaries are detected. "
                     "When interlocking perimeters cross from over-interlocking to non-interlocking regions, "
                     "the flow rate must change. This setting determines how frequently boundaries are checked.\n\n"
                     "• Precise (1mm): Highest accuracy, checks every 1mm. Best quality at boundaries.\n"
                     "• Standard (2mm): Good balance of accuracy and speed.\n"
                     "• Relaxed (4mm): Faster slicing, minor boundary imprecision.\n"
                     "• Minimal (8mm): Fastest slicing, noticeable imprecision at boundaries.\n\n"
                     "Lower values increase slicing time but improve flow accuracy at zone boundaries.");
    def->set_enum<InterlockFlowDetection>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"precise", L("Precise")}, {"standard", L("Standard")}, {"relaxed", L("Relaxed")}, {"minimal", L("Minimal")}});
    def->width = 10; // Fit dropdown text
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<InterlockFlowDetection>(ifdStandard));

    def = this->add("post_process", coStrings);
    def->label = L("Post-processing scripts");
    def->tooltip = L("If you want to process the output G-code through custom scripts, "
                     "just list their absolute paths here. Separate multiple scripts with a semicolon. "
                     "Scripts will be passed the absolute path to the G-code file as the first argument, "
                     "and they can access the preFlight config settings by reading environment variables.");
    def->gui_flags = "serialized";
    def->multiline = true;
    def->full_width = true;
    def->height = 6;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("export_script_enabled", coBool);
    def->label = L("Enable export script");
    def->category = L("Output options");
    def->tooltip = L("When enabled, an 'Export to Script' option appears in the export menu. "
                     "The configured Python script receives the G-code data and handles output - "
                     "saving to disk, uploading via FTP, or both.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("export_script", coString);
    def->label = L("Export script");
    def->category = L("Output options");
    def->tooltip = L("Path to a Python script that handles G-code export. "
                     "The script must define an export(gcode) function that receives a gcode object "
                     "with .data (list of G-code lines) and .filename (suggested output name).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("preprocessing_enabled_filament", coBool);
    def->label = L("Enable preprocessing");
    def->category = L("Preprocessing");
    def->tooltip = L("Enable Python preprocessing scripts for this filament profile. "
                     "Scripts run during slicing and can read/modify G-code moves.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("preprocessing_enabled_print", coBool);
    def->label = L("Enable preprocessing");
    def->category = L("Preprocessing");
    def->tooltip = L("Enable Python preprocessing scripts for this print profile. "
                     "Scripts run during slicing and can read/modify G-code moves.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("preprocessing_enabled_printer", coBool);
    def->label = L("Enable preprocessing");
    def->category = L("Preprocessing");
    def->tooltip = L("Enable Python preprocessing scripts for this printer profile. "
                     "Scripts run during slicing and can read/modify G-code moves.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("preprocessing_scripts_filament", coStrings);
    def->label = L("Preprocessing scripts");
    def->category = L("Preprocessing");
    def->tooltip = L("Ordered list of Python preprocessing script paths for this filament profile.");
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("preprocessing_scripts_print", coStrings);
    def->label = L("Preprocessing scripts");
    def->category = L("Preprocessing");
    def->tooltip = L("Ordered list of Python preprocessing script paths for this print profile.");
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("preprocessing_scripts_printer", coStrings);
    def->label = L("Preprocessing scripts");
    def->category = L("Preprocessing");
    def->tooltip = L("Ordered list of Python preprocessing script paths for this printer profile.");
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("printer_model", coString);
    def->label = L("Printer type");
    def->tooltip = L("Type of the printer.");
    def->set_default_value(new ConfigOptionString());
    //    def->cli = ConfigOptionDef::nocli;

    def = this->add("printer_notes", coString);
    def->label = L("Printer notes");
    def->tooltip = L("You can put your notes regarding the printer here.");
    def->multiline = true;
    def->full_width = true;
    def->height = 13;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("printer_vendor", coString);
    def->label = L("Printer vendor");
    def->tooltip = L("Name of the printer vendor.");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("printer_variant", coString);
    def->label = L("Printer variant");
    def->tooltip = L(
        "Name of the printer variant. For example, the printer variants may be differentiated by a nozzle diameter.");
    def->set_default_value(new ConfigOptionString());
    //    def->cli = ConfigOptionDef::nocli;

    def = this->add("print_settings_id", coString);
    def->set_default_value(new ConfigOptionString(""));
    def->cli = ConfigOptionDef::nocli;

    def = this->add("printer_settings_id", coString);
    def->set_default_value(new ConfigOptionString(""));
    def->cli = ConfigOptionDef::nocli;

    def = this->add("physical_printer_settings_id", coString);
    def->set_default_value(new ConfigOptionString(""));
    def->cli = ConfigOptionDef::nocli;

    def = this->add("raft_contact_distance", coFloat);
    def->label = L("Raft contact Z distance");
    def->category = L("Support material");
    def->tooltip = L("The vertical distance between object and raft. Ignored for soluble interface.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def = this->add("raft_expansion", coFloat);
    def->label = L("Raft expansion");
    def->category = L("Support material");
    def->tooltip = L("Expansion of the raft in XY plane for better stability.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(1.5));

    def = this->add("raft_first_layer_density", coPercent);
    def->label = L("First layer density");
    def->category = L("Support material");
    def->tooltip = L("Density of the first raft or support layer.");
    def->sidetext = L("%");
    def->min = 10;
    def->max = 100;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionPercent(90));

    def = this->add("raft_first_layer_expansion", coFloat);
    def->label = L("First layer expansion");
    def->category = L("Support material");
    def->tooltip = L("Expansion of the first raft or support layer to improve adhesion to the build plate.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(3.));

    def = this->add("raft_layers", coInt);
    def->label = L("Raft layers");
    def->category = L("Support material");
    def->tooltip = L("The object will be raised by this number of layers, and support material "
                     "will be generated under it.");
    def->sidetext = L("layers");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("resolution", coFloat);
    def->label = L("Slice resolution");
    def->tooltip = L("Minimum detail resolution, used to simplify the input file for speeding up "
                     "the slicing job and reducing memory usage. High-resolution models often carry "
                     "more detail than printers can render. Set to zero to disable any simplification "
                     "and use full resolution from input.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("gcode_resolution", coFloat);
    def->label = L("G-code resolution");
    def->tooltip = L(
        "Maximum deviation of exported G-code paths from their full resolution counterparts. "
        "Very high resolution G-code requires huge amount of RAM to slice and preview, "
        "also a 3D printer may stutter not being able to process a high resolution G-code in a timely manner. "
        "On the other hand, a low resolution G-code will produce a low poly effect and because "
        "the G-code reduction is performed at each layer independently, visible artifacts may be produced.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.0125));

    def = this->add("retract_before_travel", coFloats);
    def->label = L("Minimum travel after retraction");
    def->tooltip = L("Retraction is not triggered when travel moves are shorter than this length.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{2.});

    def = this->add("retract_before_wipe", coPercents);
    def->label = L("Retract amount before wipe");
    def->tooltip = L("With bowden extruders, it may be wise to do some amount of quick retract "
                     "before doing the wipe movement.");
    def->sidetext = L("%");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercents{0.});

    def = this->add("wipe_extend", coBools);
    def->label = L("Extend wipe");
    def->tooltip = L("When enabled, the wipe move continues in the same direction as the last extrusion move. "
                     "When disabled (default), the wipe follows the perimeter loop for the duration of the move.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("wipe_length", coFloats);
    def->label = L("Wipe length");
    def->tooltip = L("Length of the wipe move. When using firmware retraction or without "
                     "'Wipe while retracting', the wipe will be a pure travel move (no retraction). "
                     "Set to 0 to use the default wipe behavior based on retraction length.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_layer_change", coBools);
    def->label = L("Retract on layer change");
    def->tooltip = L("This flag enforces a retraction whenever a Z move is done.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("retract_length", coFloats);
    def->label = L("Retraction length");
    def->full_label = L("Retraction length");
    def->tooltip = L("When retraction is triggered, filament is pulled back by the specified amount "
                     "(the length is measured on raw filament, before it enters the extruder).");
    def->sidetext = L("mm (zero to disable)");
    def->set_default_value(new ConfigOptionFloats{2.});

    def = this->add("retract_length_toolchange", coFloats);
    def->label = L("Length");
    def->full_label = L("Retraction Length (Toolchange)");
    def->tooltip = L("When retraction is triggered before changing tool, filament is pulled back "
                     "by the specified amount (the length is measured on raw filament, before it enters "
                     "the extruder).");
    def->sidetext = L("mm (zero to disable)");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{10.});

    def = this->add("travel_slope", coFloats);
    def->label = L("Ramping slope angle");
    def->tooltip = L("Slope of the ramp in the initial phase of the travel.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 90;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.0});

    def = this->add("travel_ramping_lift", coBools);
    def->label = L("Use ramping lift");
    def->tooltip = L("Generates a ramping lift instead of lifting the extruder directly upwards. "
                     "The travel is split into two phases: the ramp and the standard horizontal travel. "
                     "This option helps reduce stringing.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("travel_max_lift", coFloats);
    def->label = L("Maximum ramping lift");
    def->tooltip = L("Maximum lift height of the ramping lift. It may not be reached if the next position "
                     "is close to the old one.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max_literal = 1000;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.0});

    def = this->add("travel_lift_before_obstacle", coBools);
    def->label = L("Steeper ramp before obstacles");
    def->tooltip = L("If enabled, preFlight detects obstacles along the travel path and makes the slope steeper "
                     "in case an obstacle might be hit during the initial phase of the travel.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("nozzle_high_flow", coBools);
    def->label = L("High flow nozzle");
    def->tooltip = L(
        "Whether the nozzle installed on each extruder is a high flow nozzle. The nozzle editor sets it with the "
        "extruder's nozzle.");
    def->mode = comExpert;
    def->readonly = true;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("retract_lift", coFloats);
    def->label = L("Lift height");
    def->tooltip = L("Lift height applied before travel.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max_literal = 1000;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_lift_above", coFloats);
    def->label = L("Above Z");
    def->full_label = L("Only lift Z above");
    def->tooltip = L("If you set this to a positive value, Z lift will only take place above the specified "
                     "absolute Z. You can tune this setting for skipping lift on the first layers.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_lift_below", coFloats);
    def->label = L("Below Z");
    def->full_label = L("Only lift Z below");
    def->tooltip = L("If you set this to a positive value, Z lift will only take place below "
                     "the specified absolute Z. You can tune this setting for limiting lift "
                     "to the first layers.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_restart_extra", coFloats);
    def->label = L("Deretraction extra length");
    def->tooltip = L("When the retraction is compensated after the travel move, the extruder will push "
                     "this additional amount of filament. This setting is rarely needed.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_restart_extra_toolchange", coFloats);
    def->label = L("Extra length on restart");
    def->tooltip = L("When the retraction is compensated after changing tool, the extruder will push "
                     "this additional amount of filament.");
    def->sidetext = L("mm");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_speed", coFloats);
    def->label = L("Retraction speed");
    def->full_label = L("Retraction speed");
    def->tooltip = L("The speed for retractions (it only applies to the extruder motor).");
    def->sidetext = L("mm/s");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{40.});

    def = this->add("deretract_speed", coFloats);
    def->label = L("Deretraction speed");
    def->full_label = L("Deretraction speed");
    def->tooltip = L("The speed for loading of a filament into extruder after retraction "
                     "(it only applies to the extruder motor). If left to zero, the retraction speed is used.");
    def->sidetext = L("mm/s");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("external_seam_gap_distance", coFloatOrPercent);
    def->label = L("External seam gap");
    def->tooltip = L("The distance between the endpoints of the outer wall's loop. "
                     "Positive values will shorten and interrupt the loop slightly to reduce the seam. "
                     "Negative values will extend the loop, causing the endpoints to overlap slightly. "
                     "When percents are used, the distance is derived from the nozzle diameter. "
                     "Set to zero to disable this feature.");
    def->sidetext = L("mm or %");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent{15., true});

    def = this->add("seam_gap_distance", coFloatOrPercent);
    def->label = L("Internal seam gap");
    def->tooltip = L("The distance between the endpoints of every other closed loop: the inner walls, and the "
                     "loops of skirt, brim, support and concentric infill. "
                     "Positive values will shorten and interrupt the loop slightly to reduce the seam. "
                     "Negative values will extend the loop, causing the endpoints to overlap slightly. "
                     "When percents are used, the distance is derived from the nozzle diameter. "
                     "Set to zero to disable this feature.");
    def->sidetext = L("mm or %");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent{15., true});

    def = this->add("seam_position", coEnum);
    def->label = L("Seam position");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Position of perimeters starting points.");
    def->set_enum<SeamPosition>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"random", L("Random")}, {"nearest", L("Nearest")}, {"aligned", L("Aligned")}, {"rear", L("Rear")}});
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<SeamPosition>(spAligned));

    def = this->add("staggered_inner_seams", coBool);
    def->label = L("Staggered inner seams");
    // TRN PrintSettings: "Staggered inner seams"
    def->tooltip = L(
        "This option causes the inner seams to be shifted backwards based on their depth, forming a zigzag pattern.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("seam_type", coEnum);
    def->label = L("Seam type");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Controls how the seam point on external perimeters is shaped to hide start/stop blobs.\n\n"
                     "Regular - No seam shaping. Standard seam behavior.\n\n"
                     "Nip/Tuck - Creates a V-shaped channel one perimeter deep at the seam. Both the start and "
                     "end of the external perimeter are pushed inward, and the first inner perimeter is trimmed "
                     "to absorb the disturbance.\n\n"
                     "Nip - Only the start of the external perimeter is pushed inward at the seam. The end "
                     "remains on the normal path. The inner perimeter is trimmed on the start side only.\n\n"
                     "Tuck - Only the end of the external perimeter is pushed inward at the seam. The start "
                     "remains on the normal path. The inner perimeter is trimmed on the end side only.\n\n"
                     "Alt. Nip/Tuck - Alternates between Nip on even layers and Tuck on odd layers. "
                     "This distributes the seam disturbance across both sides of the junction, preventing "
                     "a consistent bulge on one side.\n\n"
                     "Note: All non-Regular modes require multiple perimeters and are not used in Spiral Vase mode.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SeamNotchType>(sntRegular));
    def->set_enum<SeamNotchType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"regular", L("Regular")},
                                                                             {"niptuck", L("Nip/Tuck")},
                                                                             {"nip", L("Nip")},
                                                                             {"tuck", L("Tuck")},
                                                                             {"alternating", L("Alt. Nip/Tuck")}});

    def = this->add("seam_notch_width", coFloat);
    def->label = L("Seam notch width");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Width of the V-shaped notch as a multiple of the external perimeter extrusion width. "
                     "In Nip/Tuck mode, this is the full notch width across both sides of the seam. "
                     "In Nip or Tuck mode, only half the width is used since only one side of the seam is shaped. "
                     "The depth is automatically calculated from perimeter spacing. "
                     "Wider values are more forgiving for blobs but create a larger surface depression. "
                     "Narrower values are subtler.");
    def->sidetext = L("x ext. width");
    // Below half a width the fixed-depth V is a perpendicular stab and the Nip/Tuck clip on the
    // non-notched side approaches a full bead.
    def->min = 0.5;
    def->max = 3;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2.0));

    def = this->add("seam_notch_angle", coFloat);
    def->label = L("Seam notch corner threshold");
    def->category = L("Layers and Perimeters");
    def->tooltip = L(
        "Controls where seam notching is applied based on corner sharpness. "
        "At sharp corners the seam is naturally hidden by the geometry, so notching "
        "is unnecessary.\n\n"
        "Seams on corners sharper than this angle are skipped. The default of 44\u00B0 means any corner "
        "of 44\u00B0 or less is considered sharp enough to hide the seam on its own - just under 45\u00B0, "
        "where a clean fold already conceals the junction.\n\n"
        "Set to 0 to apply seam notching everywhere regardless of corner angle.");
    def->sidetext = L("\u00B0");
    def->min = 0;
    def->max = 90;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(44.0));

    def = this->add("scarf_seam_placement", coEnum);
    def->label = L("Scarf joint placement");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Where to place scarf joint seam.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<ScarfSeamPlacement>(ScarfSeamPlacement::nowhere));
    def->set_enum<ScarfSeamPlacement>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        // TRN: Drop-down option for 'Scarf joint placement' parameter.
        {"nowhere", L("Nowhere")},
        // TRN: Drop-down option for 'Scarf joint placement' parameter.
        {"contours", L("Contours")},
        {"everywhere", L("Everywhere")}});

    def = this->add("scarf_seam_only_on_smooth", coBool);
    def->label = L("Scarf joint only on smooth perimeters");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Only use the scarf joint when the perimeter is smooth.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("scarf_seam_start_height", coPercent);
    def->label = L("Scarf start height");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Start height of the scarf joint specified as fraction of the current layer height.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(0));

    def = this->add("scarf_seam_entire_loop", coBool);
    def->label = L("Scarf joint around entire perimeter");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Extend the scarf around entire length of the perimeter.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("scarf_seam_length", coFloat);
    def->label = L("Scarf joint length");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Length of the scarf joint.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(20));

    def = this->add("scarf_seam_max_segment_length", coFloat);
    def->label = L("Max scarf joint segment length");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Maximum length of any scarf joint segment.");
    def->sidetext = L("mm");
    def->min = 0.15f;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def = this->add("scarf_seam_on_inner_perimeters", coBool);
    def->label = L("Scarf joint on inner perimeters");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Use scarf joint on inner perimeters.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("skirt_distance", coFloat);
    def->label = L("Distance from brim/object");
    def->tooltip = L("Distance between skirt and brim (when draft shield is not used) or objects.");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(6));

    def = this->add("skirt_height", coInt);
    def->label = L("Skirt height");
    def->tooltip = L("Height of skirt expressed in layers.");
    def->sidetext = L("layers");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("draft_shield", coEnum);
    def->label = L("Draft shield");
    def->tooltip = L(
        "With draft shield active, Distance from brim/object is measured from the object. The skirt may cross the brim.\n"
        "Enabled = skirt is as tall as the highest printed object.\n"
        "Limited = skirt is as tall as Skirt height.\n"
        "This is useful to protect an ABS or ASA print from warping and detaching from the build plate due to wind draft.");
    def->set_enum<DraftShield>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"disabled", L("Disabled")}, {"limited", L("Limited")}, {"enabled", L("Enabled")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<DraftShield>(dsDisabled));

    def = this->add("skirts", coInt);
    def->label = L("Loops (minimum)");
    def->full_label = L("Skirt Loops");
    def->tooltip = L("Number of loops for the skirt. If the Minimum Extrusion Length option is set, "
                     "the number of loops might be greater than the one configured here. Set this to zero "
                     "to disable skirt completely.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("slowdown_below_layer_time", coInts);
    def->label = L("Slow down if layer print time is below");
    def->tooltip = L("If layer print time is estimated below this number of seconds, print moves "
                     "speed will be scaled down to extend duration to this value.");
    def->sidetext = L("approximate seconds");
    def->min = 0;
    def->max = 1000;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInts{5});

    def = this->add("dont_slow_down_outer_wall", coBools);
    def->label = L("Don't slow down outer walls");
    def->tooltip = L("If enabled, outer wall speed will not be reduced to meet the minimum layer time. "
                     "This prevents wall thickness variation on thin-walled parts where the cooling "
                     "slowdown would otherwise cause over-extrusion at reduced speeds.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("small_perimeter_speed", coFloatOrPercent);
    def->label = L("Small perimeters");
    def->category = L("Speed");
    def->tooltip = L("Speed for perimeters no larger than the small perimeter diameter (usually holes). "
                     "A percentage is recommended - it will be calculated as a percentage of "
                     "the perimeter speed, whether set manually or calculated by auto speed. "
                     "Set to zero to calculate it from the filament max volumetric flow.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "perimeter_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(15, false));

    def = this->add("small_perimeter_diameter", coFloat);
    def->label = L("Small perimeter diameter");
    def->category = L("Speed");
    def->tooltip = L("A perimeter no longer than the circumference of a circle of this diameter is a small "
                     "perimeter and prints at the small perimeter speed. Set to zero to never apply the "
                     "small perimeter speed.");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(13));

    def = this->add("solid_infill_below_area", coFloat);
    def->label = L("Solid infill threshold area");
    def->category = L("Infill");
    def->tooltip = L("Force solid infill for regions having a smaller area than the specified threshold.");
    def->sidetext = L("mm²");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(70));

    def = this->add("solid_infill_extruder", coInt);
    def->label = L("Solid infill extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing solid infill.");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("solid_infill_every_layers", coInt);
    def->label = L("Solid infill every");
    def->category = L("Infill");
    def->tooltip = L("This feature allows to force a solid layer every given number of layers. "
                     "Zero to disable. You can set this to any value (for example 9999); "
                     "preFlight will automatically choose the maximum possible number of layers "
                     "to combine according to nozzle diameter and layer height.");
    def->sidetext = L("layers");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("solid_infill_extrusion_width", coFloatOrPercent);
    def->label = L("Solid infill");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to set a manual extrusion width for infill for solid surfaces. "
        "If left zero, default extrusion width will be used if set, otherwise 1.125 x nozzle diameter will be used. "
        "If expressed as percentage (for example 90%) it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("solid_infill_speed", coFloatOrPercent);
    def->label = L("Solid infill");
    def->category = L("Speed");
    def->tooltip = L("Speed for printing solid regions (top/bottom/internal horizontal shells). "
                     "This can be expressed as a percentage (for example: 80%) over the default "
                     "infill speed above. Set to zero for auto.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "infill_speed";
    def->aliases = {"solid_infill_feed_rate"};
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(20, false));

    def = this->add("solid_layers", coInt);
    def->label = L("Solid layers");
    def->tooltip = L("Number of solid layers to generate on top and bottom surfaces.");
    def->shortcut.push_back("top_solid_layers");
    def->shortcut.push_back("bottom_solid_layers");
    def->min = 0;

    def = this->add("solid_min_thickness", coFloat);
    def->label = L("Minimum thickness of a top / bottom shell");
    def->tooltip = L("Minimum thickness of a top / bottom shell");
    def->shortcut.push_back("top_solid_min_thickness");
    def->shortcut.push_back("bottom_solid_min_thickness");
    def->min = 0;

    def = this->add("spiral_vase", coBool);
    def->label = L("Spiral vase");
    def->tooltip = L("This feature will raise Z gradually while printing a single-walled object "
                     "in order to remove any visible seam. This option requires a single perimeter, "
                     "no infill, no top solid layers and no support material. You can still set "
                     "any number of bottom solid layers as well as skirt/brim loops. "
                     "It won't work when printing more than one single object.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("standby_temperature_delta", coInt);
    def->label = L("Temperature variation");
    // TRN PrintSettings : "Ooze prevention" > "Temperature variation"
    def->tooltip = L("Temperature difference to be applied when an extruder is not active. "
                     "The value is not used when Idle temperature is set in Filament Settings.");
    def->sidetext = "∆°C";
    def->min = -max_temp;
    def->max = max_temp;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInt(-5));

    def = this->add("autoemit_temperature_commands", coBool);
    def->label = L("Emit temperature commands automatically");
    def->tooltip = L("When enabled, preFlight will check whether your custom Start G-Code contains G-codes to set "
                     "extruder, build plate or chamber temperature (M104, M109, M140, M190, M141 and M191). "
                     "If so, the temperatures will not be emitted automatically so you're free to customize "
                     "the order of heating commands and other custom actions. Note that you can use "
                     "placeholder variables for all preFlight settings, so you can put "
                     "a \"M109 S[first_layer_temperature]\" command wherever you want.\n"
                     "If your custom Start G-Code does NOT contain these G-codes, "
                     "preFlight will execute the Start G-Code after heated chamber was set to its temperature, "
                     "build plate reached its target temperature and extruder just started heating.\n\n"
                     "When disabled, preFlight will NOT emit commands to heat up extruder, build plate or chamber, "
                     "leaving all to Custom Start G-Code.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("custom_parameters_printer", coString);
    def->label = L("Custom printer parameters");
    def->tooltip = custom_parameter_tooltip_templ;
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("start_gcode", coString);
    def->label = L("Start G-code");
    def->tooltip = L("This start procedure is inserted at the beginning. Temperature commands may be added before it "
                     "when Emit temperature commands automatically is enabled.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("custom_parameters_filament", coStrings);
    def->label = L("Custom filament parameters");
    def->tooltip = custom_parameter_tooltip_templ;
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("start_filament_gcode", coStrings);
    def->label = L("Start G-code");
    def->tooltip = L("This start procedure is inserted at the beginning, after any printer start gcode (and "
                     "after any toolchange to this filament in case of multi-material printers). "
                     "This is used to override settings for a specific filament. If preFlight detects "
                     "M104, M109, M140 or M190 in your custom codes, such commands will "
                     "not be prepended automatically so you're free to customize the order "
                     "of heating commands and other custom actions. Note that you can use placeholder variables "
                     "for all preFlight settings, so you can put a \"M109 S[first_layer_temperature]\" command "
                     "wherever you want. If you have multiple extruders, the gcode is processed "
                     "in extruder order.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("color_change_gcode", coString);
    def->label = L("Color change G-code");
    def->tooltip = L("This G-code will be used as a code for the color change");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString("M600"));

    def = this->add("pause_print_gcode", coString);
    def->label = L("Pause Print G-code");
    def->tooltip = L("This G-code will be used as a code for the pause print");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString("M601"));

    def = this->add("template_custom_gcode", coString);
    def->label = L("Custom G-code");
    def->tooltip = L("This G-code will be used as a custom code");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("single_extruder_multi_material", coBool);
    def->label = L("Single Extruder Multi Material");
    def->tooltip = L("The printer multiplexes filaments into a single hot end.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("single_extruder_multi_material_priming", coBool);
    def->label = L("Prime all printing extruders");
    def->tooltip = L(
        "If enabled, all printing extruders will be primed at the front edge of the build plate at the start of the print.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("wipe_tower_no_sparse_layers", coBool);
    def->label = L("No sparse layers (EXPERIMENTAL)");
    def->tooltip = L("If enabled, the wipe tower will not be printed on layers with no toolchanges. "
                     "On layers with a toolchange, extruder will travel downward to print the wipe tower. "
                     "User is responsible for ensuring there is no collision with the print.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("slice_closing_radius", coFloat);
    def->label = L("Slice gap closing radius");
    def->category = L("Advanced");
    def->tooltip = L(
        "Cracks smaller than 2x gap closing radius are being filled during the triangle mesh slicing. "
        "The gap closing operation may reduce the final print resolution, therefore it is advisable to keep the value reasonably low.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.049));

    def = this->add("slicing_mode", coEnum);
    def->label = L("Slicing Mode");
    def->category = L("Advanced");
    def->tooltip = L(
        "Use \"Even-odd\" for 3DLabPrint airplane models. Use \"Close holes\" to close all holes in the model.");
    def->set_enum<SlicingMode>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"regular", L("Regular")}, {"even_odd", L("Even-odd")}, {"close_holes", L("Close holes")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SlicingMode>(SlicingMode::Regular));

    def = this->add("support_material", coBool);
    def->label = L("Generate support material");
    def->category = L("Support material");
    def->tooltip = L("Enable support material generation.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_material_auto", coBool);
    def->label = L("Auto generated supports");
    def->category = L("Support material");
    def->tooltip = L("If checked, supports will be generated automatically based on the overhang threshold value."
                     " If unchecked, supports will be generated inside the \"Support Enforcer\" volumes only.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("support_material_xy_spacing", coFloatOrPercent);
    def->label = L("XY separation between an object and its support");
    def->category = L("Support material");
    def->tooltip = L("XY separation between an object and its support. If expressed as percentage "
                     "(for example 50%), it will be calculated over external perimeter width.");
    def->sidetext = L("mm or %");
    def->ratio_over = "external_perimeter_extrusion_width";
    def->min = 0;
    def->max_literal = 10;
    def->mode = comAdvanced;
    // Default is half the external perimeter width.
    def->set_default_value(new ConfigOptionFloatOrPercent(50, true));

    def = this->add("support_material_angle", coFloat);
    def->label = L("Pattern angle");
    def->category = L("Support material");
    def->tooltip = L("Use this setting to rotate the support material pattern on the horizontal plane.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 359;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("support_material_buildplate_only", coBool);
    def->label = L("Support on build plate only");
    def->category = L("Support material");
    def->tooltip = L(
        "Only generate support on the build plate. Supports that cannot grow from the build plate are "
        "removed instead of resting on the object. Applies only to auto-generated Snug, Grid and Organic "
        "supports and to painted Organic supports. Painted Snug and Grid supports are always placed "
        "exactly where painted. Baobab supports use their own \"Plant trunks on object\" setting instead.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_material_contact_distance", coEnum);
    def->label = L("Top contact Z distance");
    def->category = L("Support material");
    def->tooltip = L("The vertical distance between object and support material interface. "
                     "Setting this to No gap will also prevent preFlight from using bridge flow and speed "
                     "for the first object layer.\n\n"
                     "Without interface layers, only No gap or Full layer height are effective. "
                     "Half layer and Custom values require interface layers for precise gap control.");
    def->set_enum<SupportTopContactGap>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"no_gap", L("No gap")},
                                                                             {"half_layer", L("Half layer height")},
                                                                             {"full_layer", L("Full layer height")},
                                                                             {"custom", L("Custom")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SupportTopContactGap>(stcgNoGap));

    def = this->add("support_material_contact_distance_custom", coFloat);
    def->label = L("Custom top contact gap");
    def->category = L("Support material");
    def->tooltip = L("Custom vertical distance between object and support material interface. "
                     "Only used when Top contact Z distance is set to Custom. "
                     "The gap is achieved by adjusting interface layer heights. "
                     "With very few interface layers (0-1), the exact gap may be approximated.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.2));

    def = this->add("support_material_top_contact_extrusion_width", coPercent);
    def->label = L("Top contact extrusion width");
    def->category = L("Support material");
    def->tooltip = L("Width of extrusions for the top support interface layer, as a percentage of the interface width. "
                     "Lower values create thinner extrusions for easier separation from the supported surface. "
                     "100% uses the full interface width.\n\n"
                     "The actual width will never go below the layer height to prevent extrusion errors.\n\n"
                     "Without interface layers, this setting only applies when "
                     "Top contact Z distance is set to 0 (no gap).");
    def->sidetext = L("%");
    def->min = 50;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("support_material_bottom_contact_distance", coEnum);
    def->label = L("Bottom contact Z distance");
    def->category = L("Support material");
    def->tooltip = L("The vertical distance between the object top surface and the support material interface. "
                     "Options are relative to layer height to ensure proper alignment when supports merge.");
    def->set_enum<SupportBottomContactGap>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"no_gap", L("No gap")}, {"half_layer", L("Half layer height")}, {"full_layer", L("Full layer height")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SupportBottomContactGap>(sbcgNoGap));

    def = this->add("support_material_bottom_contact_extrusion_width", coPercent);
    def->label = L("Bottom contact extrusion width");
    def->category = L("Support material");
    def->tooltip = L("Width of extrusions for the bottom contact layer when using half-layer gap, "
                     "as a percentage of the interface width. "
                     "Lower values create a larger gap for easier support removal. "
                     "Height is always 50% of layer height; this controls the width.\n\n"
                     "The actual width will never go below the extrusion height to prevent extrusion errors.\n");
    def->sidetext = L("%");
    def->min = 50;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("support_material_enforce_layers", coInt);
    def->label = L("Enforce support for the first");
    def->category = L("Support material");
    def->tooltip = L("Generate support material for the specified number of layers counting from bottom, "
                     "regardless of whether normal support material is enabled or not and regardless "
                     "of any angle threshold. This is useful for getting more adhesion of objects "
                     "having a very thin or poor footprint on the build plate.");
    def->sidetext = L("layers");
    def->full_label = L("Enforce support for the first n layers");
    def->min = 0;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("support_material_extruder", coInt);
    def->label = L("Support material extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing support material, raft and skirt "
                     "(1+, 0 to use the current extruder to minimize tool changes).");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("support_material_extrusion_width", coFloatOrPercent);
    def->label = L("Support material");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to set a manual extrusion width for support material. "
        "If left zero, default extrusion width will be used if set, otherwise nozzle diameter will be used. "
        "If expressed as percentage (for example 90%) it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("support_material_interface_extrusion_width", coFloatOrPercent);
    def->label = L("Support material interface");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to set a manual extrusion width for support interface layers. "
        "If left zero, the Support material extrusion width will be used. "
        "If expressed as percentage (for example 90%) it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("support_material_interface_contact_loops", coBool);
    def->label = L("Interface loops");
    def->category = L("Support material");
    def->tooltip = L("Cover the top contact layer of the supports with loops. Disabled by default.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_material_interface_extruder", coInt);
    def->label = L("Support material interface extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing support material interface "
                     "(1+, 0 to use the current extruder to minimize tool changes). This affects raft too.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("support_material_interface_layers", coInt);
    def->label = L("Top interface layers");
    def->category = L("Support material");
    def->tooltip = L("Number of solid interface layers between the support structure and the object. "
                     "These layers distribute the gap specified in 'Top contact Z distance' - more layers "
                     "allow finer gap control. With fewer layers, the exact gap may not be achievable and "
                     "will be approximated within safe extrusion limits (25-75% of nozzle diameter per layer).");
    def->sidetext = L("layers");
    def->min = 0;
    def->set_enum_values(ConfigOptionDef::GUIType::i_enum_open,
                         std::initializer_list<std::pair<std::string_view, std::string_view>>{{"0", L("0 (none)")},
                                                                                              {"1", L("1 (sparse)")},
                                                                                              {"2", L("2 (moderate)")},
                                                                                              {"3", L("3 (default)")},
                                                                                              {"4", L("4 (dense)")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("support_material_bottom_interface_layers", coInt);
    def->label = L("Bottom interface layers");
    def->category = L("Support material");
    def->tooltip = L("Number of interface layers to insert between the object(s) and support material. "
                     "Set to -1 to use the same value as 'Top interface layers'.");
    def->sidetext = L("layers");
    def->min = -1;
    def->set_enum_values(ConfigOptionDef::GUIType::i_enum_open,
                         std::initializer_list<std::pair<std::string_view, std::string_view>>{
                             //TRN Print Settings: "Bottom interface layers". Have to be as short as possible
                             {"-1", L("Same as top")},
                             {"0", L("0 (none)")},
                             {"1", L("1 (sparse)")},
                             {"2", L("2 (moderate)")},
                             {"3", L("3 (default)")},
                             {"4", L("4 (dense)")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(-1));

    def = this->add("support_material_closing_radius", coFloat);
    def->label = L("Closing radius");
    def->category = L("Support material");
    def->tooltip = L("Fills in small holes and gaps in the support. For Snug supports, support areas closer "
                     "together than twice this are merged into one. For Organic and Baobab supports, a hole in "
                     "the support interface is filled in when it is smaller than a circle of this radius, so larger "
                     "values fill larger holes. Set to 0 to turn this off.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2));

    def = this->add("support_material_min_area", coFloat);
    def->label = L("Minimum support area");
    def->category = L("Support material");
    def->tooltip = L("Paint-on support regions smaller than this area will be filtered out. "
                     "This prevents accidental tiny paint specs from generating support structures.\n\n"
                     "Reference - circle diameter to area:\n"
                     "• 0.5mm diameter = 0.2 mm²\n"
                     "• 1.0mm diameter = 0.79 mm²\n"
                     "• 1.5mm diameter = 1.77 mm²\n"
                     "• 2.0mm diameter = 3.14 mm²\n\n"
                     "Set to 0 to disable filtering.");
    def->sidetext = L("mm²");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.7));

    def = this->add("support_material_interface_spacing", coFloat);
    def->label = L("Interface pattern spacing");
    def->category = L("Support material");
    def->tooltip = L("Spacing between interface lines. Set zero to get a solid interface.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("support_material_interface_speed", coFloatOrPercent);
    def->label = L("Support material interface");
    def->category = L("Support material");
    def->tooltip = L("Speed for printing support material interface layers. If expressed as percentage "
                     "(for example 50%) it will be calculated over support material speed.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "support_material_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(100, true));

    def = this->add("support_material_pattern", coEnum);
    def->label = L("Pattern");
    def->category = L("Support material");
    def->tooltip = L("Pattern used to generate support material.");
    def->set_enum<SupportMaterialPattern>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"rectilinear", L("Rectilinear")}, {"rectilinear-grid", L("Rectilinear grid")}, {"honeycomb", L("Honeycomb")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SupportMaterialPattern>(smpRectilinear));

    def = this->add("support_material_bridge_no_gap", coBool);
    def->label = L("Bridge fill when \"no gap\" selected");
    def->category = L("Support material");
    def->tooltip = L("When enabled, bottom surfaces use bridge infill instead of solid infill "
                     "when support contact distance is set to \"no gap\". Bridge infill uses "
                     "slower speeds and flow rates optimized for printing over air.\n\n"
                     "When disabled (default), all bottom surfaces use solid infill when "
                     "\"no gap\" is selected, since the support provides a stable printing surface.\n\n"
                     "Note: This applies to all bottom surfaces, not just areas with support underneath.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_material_interface_pattern", coEnum);
    def->label = L("Interface pattern");
    def->category = L("Support material");
    def->tooltip = L("Pattern used to generate support material interface. "
                     "Default pattern for non-soluble support interface is Rectilinear, "
                     "while default pattern for soluble support interface is Concentric.");
    def->set_enum<SupportMaterialInterfacePattern>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"auto", L("Default")}, {"rectilinear", L("Rectilinear")}, {"concentric", L("Concentric")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SupportMaterialInterfacePattern>(smipRectilinear));

    def = this->add("support_material_spacing", coFloat);
    def->label = L("Pattern spacing");
    def->category = L("Support material");
    def->tooltip = L("Spacing between support material lines.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2.5));

    def = this->add("support_material_speed", coFloat);
    def->label = L("Support material");
    def->category = L("Support material");
    def->tooltip = L("Speed for printing support material.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(60));

    def = this->add("support_material_style", coEnum);
    def->label = L("Style");
    def->category = L("Support material");
    def->tooltip = L(
        "Style and shape of the support towers for auto-generated supports. Projecting the supports into a regular grid "
        "will create more stable supports, while snug support towers will save material and reduce "
        "object scarring. Note: This setting only affects auto-generated supports. Paint-on supports "
        "specify their own type (Blocker/Snug/Grid/Organic/Baobab) and will override this setting in painted regions.");
    def->set_enum<SupportMaterialStyle>(std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"grid", L("Grid")}, {"snug", L("Snug")}, {"organic", L("Organic")}, {"baobab", L("Baobab")}});
    def->mode = comAdvanced;
    def->width = 8;
    def->set_default_value(new ConfigOptionEnum<SupportMaterialStyle>(smsGrid));

    def = this->add("support_alerts", coBool);
    def->label = L("Support alerts");
    def->category = L("Support material");
    def->tooltip = L("Analyze the stability of objects without automatic supports and report where supports are "
                     "needed. Turning this off skips the analysis and shortens every slice.");
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("support_material_threshold", coInt);
    def->label = L("Overhang threshold");
    def->category = L("Support material");
    def->tooltip = L("Support material will not be generated for overhangs whose slope angle "
                     "(90° = vertical) is above the given threshold. In other words, this value "
                     "represent the most horizontal slope (measured from the horizontal plane) "
                     "that you can print without support material. Set to zero for automatic detection "
                     "(recommended).");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 90;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("support_material_with_sheath", coBool);
    def->label = L("With sheath around the support");
    def->category = L("Support material");
    def->tooltip = L("Add a sheath (a single perimeter line) around the base support. This makes "
                     "the support more reliable, but also more difficult to remove.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("support_baobab_angle", coFloat);
    def->label = L("Maximum trunk angle");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Maximum trunk angle"
    def->tooltip = L(
        "The maximum angle of the trunks, from vertical, when they have to avoid the model. "
        "Use a lower angle to make them more vertical and more stable. Use a higher angle to be able to have more reach.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 85;
    def->set_default_value(new ConfigOptionFloat(40));

    def = this->add("support_baobab_angle_slow", coFloat);
    def->label = L("Preferred trunk angle");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Preferred trunk angle"
    def->tooltip = L(
        "The preferred angle of the trunks when they do not have to avoid the model. "
        "Use a lower angle to make them more vertical and more stable. Use a higher angle for trunks to merge faster.");
    def->sidetext = L("°");
    def->min = 10;
    def->max = 85;
    def->set_default_value(new ConfigOptionFloat(25));

    def = this->add("support_baobab_trunk_consolidation", coFloat);
    def->label = L("Trunk consolidation");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Trunk consolidation"
    def->tooltip = L("Higher values let the support use fewer trunks. A trunk is only left out when the trunks around "
                     "it can still fully support the area it would have held, so this never leaves part of the "
                     "interface unsupported. On short supports the remaining trunks often can't reach that far, and "
                     "this setting then has no effect. At 0, only trunks that support nothing are left out.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 100.f;
    def->set_default_value(new ConfigOptionFloat(4));

    def = this->add("support_baobab_canopy_density", coPercent);
    def->label = L("Canopy density");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Canopy density"
    def->tooltip = L(
        "Density of the lightning fill inside a Baobab support's canopy. The fill carries the support interface "
        "across the canopy's mouth. A higher value gives the interface more to land on but uses more material and time.");
    def->sidetext = L("%");
    def->min = 5;
    def->max = 100;
    def->set_default_value(new ConfigOptionPercent(33));

    def = this->add("support_baobab_max_canopy_angle", coFloat);
    def->label = L("Maximum canopy angle");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Maximum canopy angle"
    def->tooltip = L(
        "The maximum angle, from vertical, at which a Baobab support's canopy tapers down onto its trunk. "
        "A higher angle reaches the trunk sooner and makes a shallower canopy. It is reduced automatically "
        "where a layer would grow outward by more than half the support extrusion width, and where a "
        "leaning trunk already spends part of that allowance.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 85;
    def->set_default_value(new ConfigOptionFloat(40));

    def = this->add("support_baobab_plant_on_model", coBool);
    def->label = L("Plant trunks on object");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Plant trunks on object"
    def->tooltip = L(
        "Allow trunks to land on stable top surfaces of the object instead of always descending to the build plate. "
        "A surface qualifies when it is wide enough for the whole foot and backed by solid material beneath it.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_baobab_min_opening", coFloat);
    def->label = L("Minimum opening");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Minimum opening"
    def->tooltip = L("Trunks and branches do not route through an opening in the object narrower than this, such as "
                     "a screw hole or a slot in a floor, even when they would fit through it with the XY separation. "
                     "Such an opening counts as solid while the tree looks for a way down, so it goes around it. A "
                     "cavity that is closed at the top, such as the inside of a cap, is not an opening and keeps its "
                     "support. Set to 0 to let the tree use any opening it fits through.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 100.f;
    def->set_default_value(new ConfigOptionFloat(8));

    def = this->add("support_baobab_trunk_diameter", coFloat);
    def->label = L("Trunk diameter");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Trunk diameter"
    def->tooltip = L("The diameter of the thinnest trunks. Thicker trunks are more sturdy. "
                     "Trunks towards the base will be thicker than this.");
    def->sidetext = L("mm");
    def->min = 0.1f;
    def->max = 100.f;
    def->set_default_value(new ConfigOptionFloat(4));

    def = this->add("support_baobab_trunk_diameter_angle", coFloat);
    def->label = L("Trunk diameter angle");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Trunk diameter angle"
    def->tooltip = L("The angle of the trunks' diameter as they gradually become thicker towards the bottom. "
                     "An angle of 0 will cause the trunks to have uniform thickness over their length. "
                     "A bit of an angle can increase stability.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 15;
    def->set_default_value(new ConfigOptionFloat(5));

    def = this->add("support_baobab_trunk_distance", coFloat);
    def->label = L("Trunk distance");
    def->category = L("Support material");
    // TRN PrintSettings: "Baobab supports" > "Trunk distance"
    def->tooltip = L("How much interface area a single trunk gathers: seeds closer than this distance share a trunk, "
                     "and each canopy reaches this far from its trunk to cover its share of the interface.");
    def->sidetext = L("mm");
    def->min = 1;
    def->max = 100.f;
    def->set_default_value(new ConfigOptionFloat(8));

    def = this->add("support_tree_angle", coFloat);
    def->label = L("Maximum branch angle");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Maximum branch angle"
    def->tooltip = L(
        "The maximum angle of the branches, when the branches have to avoid the model. "
        "Use a lower angle to make them more vertical and more stable. Use a higher angle to be able to have more reach.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 85;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(40));

    def = this->add("support_tree_angle_slow", coFloat);
    def->label = L("Preferred branch angle");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Preferred branch angle"
    def->tooltip = L(
        "The preferred angle of the branches, when they do not have to avoid the model. "
        "Use a lower angle to make them more vertical and more stable. Use a higher angle for branches to merge faster.");
    def->sidetext = L("°");
    def->min = 10;
    def->max = 85;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(25));

    def = this->add("support_tree_tip_diameter", coFloat);
    def->label = L("Tip diameter");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Tip diameter"
    def->tooltip = L("Branch tip diameter for organic supports.");
    def->sidetext = L("mm");
    def->min = 0.1f;
    def->max = 100.f;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.8));

    def = this->add("support_tree_min_opening", coFloat);
    def->label = L("Minimum opening");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Minimum opening"
    def->tooltip = L("Branches do not route through an opening in the object narrower than this, such as a screw "
                     "hole or a slot in a floor, even when a branch would fit through it with the XY separation. "
                     "Such an opening counts as solid while branches look for a way down, so the tree goes around it. "
                     "A cavity that is closed at the top, such as the inside of a cap, is not an opening and keeps "
                     "its support. Set to 0 to let branches use any opening they fit through.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 100.f;
    def->set_default_value(new ConfigOptionFloat(8));

    def = this->add("support_tree_branch_diameter", coFloat);
    def->label = L("Branch diameter");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Branch diameter"
    def->tooltip = L("The diameter of the thinnest branches of organic support. Thicker branches are more sturdy. "
                     "Branches towards the base will be thicker than this.");
    def->sidetext = L("mm");
    def->min = 0.1f;
    def->max = 100.f;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2));

    def = this->add("support_tree_branch_diameter_angle", coFloat);
    // TRN PrintSettings: label of an "Organic supports" setting
    def->label = L("Branch diameter angle");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Branch diameter angle"
    def->tooltip = L("The angle of the branches' diameter as they gradually become thicker towards the bottom. "
                     "An angle of 0 will cause the branches to have uniform thickness over their length. "
                     "A bit of an angle can increase stability of the organic support.");
    def->sidetext = L("°");
    def->min = 0;
    def->max = 15;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5));

    def = this->add("support_tree_branch_diameter_double_wall", coFloat);
    def->label = L("Branch diameter with double walls");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Branch diameter"
    def->tooltip = L(
        "Branches with area larger than the area of a circle of this diameter will be printed with double walls for stability. "
        "Set this value to zero for no double walls.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 100.f;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(3));

    // Tree Support Branch distance
    // How far apart the branches need to be when they touch the model. Making this distance small will cause
    // the tree support to touch the model at more points, causing better overhang but making support harder to remove.
    def = this->add("support_tree_branch_distance", coFloat);
    // TRN PrintSettings: label of an "Organic supports" setting
    def->label = L("Branch distance");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Branch distance"
    def->tooltip = L("How far apart the branches need to be when they touch the model. "
                     "Making this distance small will cause the tree support to touch the model at more points, "
                     "causing better overhang but making support harder to remove.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("support_tree_top_rate", coPercent);
    def->label = L("Branch density");
    def->category = L("Support material");
    // TRN PrintSettings: "Organic supports" > "Branch density"
    def->tooltip = L("Adjusts the density of the support structure used to generate the tips of the branches. "
                     "A higher value results in better overhangs but the supports are harder to remove, "
                     "thus it is recommended to enable top support interfaces instead of a high branch density value "
                     "if dense interfaces are needed.");
    def->sidetext = L("%");
    def->min = 5;
    def->max_literal = 35;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(15));

    def = this->add("temperature", coInts);
    def->label = L("Other layers");
    def->tooltip = L("Nozzle temperature for layers after the first one. Set this to zero to keep "
                     "the first layer nozzle temperature for the entire print.");
    def->sidetext = L("°C");
    def->full_label = L("Nozzle temperature");
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts{200});

    def = this->add_nullable("idle_temperature", coInts);
    def->label = L("Idle temperature");
    def->tooltip = L("Nozzle temperature when the tool is currently not used in multi-tool setups."
                     "This is only used when 'Ooze prevention' is active in Print Settings.");
    def->sidetext = L("°C");
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionIntsNullable{ConfigOptionIntsNullable::nil_value()});

    def = this->add("toolchange_gcode", coString);
    def->label = L("Tool change G-code");
    def->tooltip = L(
        "This custom code is inserted before every toolchange. Placeholder variables for all preFlight settings "
        "as well as {toolchange_z}, {previous_extruder} and {next_extruder} can be used. When a tool-changing command "
        "which changes to the correct extruder is included (such as T{next_extruder}), preFlight will emit no other such command. "
        "It is therefore possible to script custom behaviour both before and after the toolchange.");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("top_infill_extrusion_width", coFloatOrPercent);
    def->label = L("Top solid infill");
    def->category = L("Extrusion Width");
    def->tooltip = L(
        "Set this to a non-zero value to set a manual extrusion width for infill for top surfaces. "
        "You may want to use thinner extrudates to fill all narrow regions and get a smoother finish. "
        "If left zero, default extrusion width will be used if set, otherwise nozzle diameter will be used. "
        "If expressed as percentage (for example 90%) it will be computed over nozzle diameter or layer height, depending on the 'Percentages relative to nozzle size' setting.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.5, false));

    def = this->add("top_solid_infill_speed", coFloatOrPercent);
    def->label = L("Top solid infill");
    def->category = L("Speed");
    def->tooltip = L("Speed for printing top solid layers (it only applies to the uppermost "
                     "external layers and not to their internal solid layers). You may want "
                     "to slow down this to get a nicer surface finish. This can be expressed "
                     "as a percentage (for example: 80%) over the solid infill speed above. "
                     "Set to zero for auto.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "solid_infill_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(15, false));

    def = this->add("top_solid_layers", coInt);
    //TRN Print Settings: "Top solid layers"
    def->label = L_CONTEXT("Top", "Layers");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Number of solid layers to generate on top surfaces.");
    def->full_label = L("Top solid layers");
    def->min = 0;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("top_solid_min_thickness", coFloat);
    def->label = L_CONTEXT("Top", "Layers");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Sets the minimum thickness of the top shell. When Top solid layers is set too low to reach it, "
                     "more top solid layers are added. This helps prevent pillowing when printing with variable layer "
                     "height.");
    def->full_label = L("Minimum top shell thickness");
    def->sidetext = L("mm");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("top_surface_flow_reduction", coPercent);
    def->label = L("Top surface flow reduction");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Lowers the flow of visible top surfaces for the best surface finish. At 3%, they print at 97% "
                     "of their normal flow. Set it to 0% to disable it.");
    def->sidetext = L("%");
    def->min = 0;
    def->max = 20;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(0));

    def = this->add("top_surface_visibility_detection", coEnum);
    def->label = L("Visibility detection");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Controls how precisely the boundary between visible and hidden perimeter segments is detected. "
                     "Higher precision means more accurate boundaries but slower slicing.\n\n"
                     "• Precise (1mm): Highest accuracy, samples every 1mm along perimeters\n"
                     "• Standard (2mm): Good balance of accuracy and speed (recommended)\n"
                     "• Relaxed (4mm): Faster slicing with slightly less precise boundaries\n"
                     "• Minimal (8mm): Fastest, may miss some visibility transitions");
    def->set_enum<TopSurfaceVisibilityDetection>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"precise", L("Precise (1mm)")},
                                                                             {"standard", L("Standard (2mm)")},
                                                                             {"relaxed", L("Relaxed (4mm)")},
                                                                             {"minimal", L("Minimal (8mm)")}});
    def->mode = comAdvanced;
    def->set_default_value(
        new ConfigOptionEnum<TopSurfaceVisibilityDetection>(TopSurfaceVisibilityDetection::tsvdStandard));

    def = this->add("merge_top_solid_infills", coBool);
    def->label = L("Merge top solid infills");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("When enabled, top solid infills will be merged with adjacent internal solid infills "
                     "to improve print efficiency. WARNING: On certain objects, this feature may incorrectly "
                     "convert solid infill into top solid infill, or cause slight misalignment of top surface "
                     "patterns. Disable if precise top surface alignment is critical.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("narrow_to_athena", coBool);
    def->label = L("Narrow to Athena");
    def->category = L("Infill");
    def->tooltip = L("Replace zigzag patterns in narrow solid infill areas with Athena variable-width fill. "
                     "Athena generates clean adaptive-width paths that follow the contour of narrow regions "
                     "without zigzags or tight loop artifacts. Areas narrower than the Narrow threshold "
                     "will be converted. Applies to internal solid, top solid, and bottom solid infill. "
                     "Does not affect bridge infill.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("narrow_to_athena_threshold", coFloat);
    def->label = L("Narrow threshold");
    def->category = L("Infill");
    def->tooltip = L("Solid infill areas (internal, top, and bottom) narrower than this many extrusion widths will use "
                     "Athena variable-width fill instead of the configured fill pattern. Only applies when "
                     "'Narrow to Athena' is enabled.");
    def->sidetext = L("x extrusion width");
    def->min = 1.0;
    def->max = 10.0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(3.0));

    def = this->add("narrow_to_athena_top_bottom", coBool);
    def->label = L("Narrow to Athena on top/bottom");
    def->category = L("Infill");
    def->tooltip = L("Also apply Narrow to Athena to top and bottom solid surfaces, not only internal solid. "
                     "Thin areas of these visible surfaces convert to a smooth Athena bead instead of the "
                     "configured pattern, while wider areas keep it. Only applies when 'Narrow to Athena' is enabled.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("travel_speed", coFloat);
    def->label = L("Travel");
    def->tooltip = L("Speed for travel moves (jumps between distant extrusion points).");
    def->sidetext = L("mm/s");
    def->aliases = {"travel_feed_rate"};
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(130));

    def = this->add("travel_speed_z", coFloat);
    def->label = L("Z travel");
    def->tooltip = L("Speed for movements along the Z axis.\nWhen set to zero, the value "
                     "is ignored and regular travel speed is used instead.");
    def->sidetext = L("mm/s");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("use_firmware_retraction", coBool);
    def->label = L("Use firmware retraction");
    def->tooltip = L("This setting uses G10 and G11 commands to have the firmware "
                     "handle the retraction. Note that this has to be supported by firmware.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("use_relative_e_distances", coBool);
    def->label = L("Use relative E distances");
    def->tooltip = L("If your firmware requires relative E values, check this, "
                     "otherwise leave it unchecked. Most firmwares use absolute values.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("use_volumetric_e", coBool);
    def->label = L("Use volumetric E");
    def->tooltip = L("This experimental setting outputs the E values in cubic millimeters "
                     "instead of linear millimeters. If your firmware doesn't already know "
                     "filament diameter(s), you can put commands like 'M200 D[filament_diameter_0] T0' "
                     "in your start G-code in order to turn volumetric mode on and use the filament "
                     "diameter of the filament selected in preFlight. The firmware must support "
                     "volumetric extrusion: Marlin and RepRapFirmware do, Klipper does not.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("time_cost", coFloat);
    def->label = L("Machine hourly rate");
    def->tooltip = L("Hourly operating cost of this printer. Combined with filament cost to calculate total job cost.");
    def->sidetext = L("/h");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("currency_symbol", coString);
    def->label = L("Currency symbol");
    def->tooltip = L("Currency symbol displayed with cost estimates (e.g. $, EUR, GBP).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("$"));

    def = this->add("variable_layer_height", coBool);
    def->label = L("Enable variable layer height feature");
    def->tooltip = L("Some printers or printer setups may have difficulties printing "
                     "with a variable layer height. Enabled by default.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("prefer_clockwise_movements", coBool);
    def->label = L("Prefer clockwise movements");
    def->tooltip = L("This setting makes the printer print loops clockwise instead of counterclockwise.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("first_travel_combine_z", coBool);
    def->label = L("Combine Z into first travel");
    def->tooltip = L("Merges the first Z move and XY move into a single XYZ travel at the start of a print and after "
                     "each tool change that occurs at a layer change. Warning: this changes how your machine "
                     "approaches the build plate. Only enable it if your start and tool-change G-code leave the nozzle "
                     "raised.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe", coBools);
    def->label = L("Wipe while retracting");
    def->tooltip = L("This flag will move the nozzle while retracting to minimize the possible blob "
                     "on leaky extruders.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("wipe_tower", coBool);
    def->label = L("Enable");
    def->tooltip = L("Multi material printers may need to prime or purge extruders on tool changes. "
                     "Extrude the excess material into the wipe tower.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wiping_volumes_matrix", coFloats);
    def->label = L("Purging volumes - matrix");
    def->tooltip = L("This matrix describes volumes (in cubic milimetres) required to purge the"
                     " new filament on the wipe tower for any given pair of tools.");
    def->set_default_value(new ConfigOptionFloats{0.,   140., 140., 140., 140., 140., 0.,   140., 140.,
                                                  140., 140., 140., 0.,   140., 140., 140., 140., 140.,
                                                  0.,   140., 140., 140., 140., 140., 0.});

    def = this->add("wiping_volumes_use_custom_matrix", coBool);
    def->label = "";
    def->tooltip = "";
    def->set_default_value(new ConfigOptionBool{false});

    def = this->add("wipe_tower_width", coFloat);
    def->label = L("Width");
    def->tooltip = L("Width of a wipe tower");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(60.));

    def = this->add("wipe_tower_brim_width", coFloat);
    def->label = L("Wipe tower brim width");
    def->tooltip = L("Wipe tower brim width");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->min = 0.;
    def->set_default_value(new ConfigOptionFloat(2.));

    def = this->add("wipe_tower_cone_angle", coFloat);
    def->label = L("Stabilization cone apex angle");
    def->tooltip = L("Angle at the apex of the cone that is used to stabilize the wipe tower. "
                     "Larger angle means wider base.");
    def->sidetext = L("°");
    def->mode = comAdvanced;
    def->min = 0.;
    def->max = 90.;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("wipe_tower_extra_spacing", coPercent);
    def->label = L("Wipe tower purge lines spacing");
    def->tooltip = L("Spacing of purge lines on the wipe tower.");
    def->sidetext = L("%");
    def->mode = comExpert;
    def->min = 100.;
    def->max = 300.;
    def->set_default_value(new ConfigOptionPercent(100.));

    def = this->add("wipe_tower_extra_flow", coPercent);
    def->label = L("Extra flow for purging");
    def->tooltip = L(
        "Extra flow used for the purging lines on the wipe tower. This makes the purging lines thicker or narrower "
        "than they normally would be. The spacing is adjusted automatically.");
    def->sidetext = L("%");
    def->mode = comExpert;
    def->min = 100.;
    def->max = 300.;
    def->set_default_value(new ConfigOptionPercent(100.));

    def = this->add("wipe_into_infill", coBool);
    def->category = L("Wipe options");
    def->label = L("Wipe into this object's infill");
    def->tooltip = L("Purging after toolchange will be done inside this object's infills. "
                     "This lowers the amount of waste but may result in longer print time "
                     " due to additional travel moves.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe_into_objects", coBool);
    def->category = L("Wipe options");
    def->label = L("Wipe into this object");
    def->tooltip = L("Object will be used to purge the nozzle after a toolchange to save material "
                     "that would otherwise end up in the wipe tower and decrease print time. "
                     "Colours of the objects will be mixed as a result.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe_tower_bridging", coFloat);
    def->label = L("Maximal bridging distance");
    def->tooltip = L("Maximal distance between supports on sparse infill sections.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(10.));

    def = this->add("wipe_tower_extruder", coInt);
    def->label = L("Wipe tower extruder");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing perimeter of the wipe tower. "
                     "Set to 0 to use the one that is available (non-soluble would be preferred).");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("xy_size_compensation", coFloat);
    def->label = L("XY Size Compensation");
    def->category = L("Advanced");
    def->tooltip = L("The object will be grown/shrunk in the XY plane by the configured value "
                     "(negative = inwards, positive = outwards). This might be useful "
                     "for fine-tuning hole sizes.");
    def->sidetext = L("mm");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    // Kept for files written before the bed types carried the offset, whose value moves into the first
    // bed type when the printer loads. Beside a list it holds the installed plate's offset in a file,
    // for versions without lists, and every load sets it to 0
    def = this->add("z_offset", coFloat);
    def->label = L("Z offset");
    def->tooltip = L("This is the Z offset of the installed build plate. preFlight adds it to every Z height in the "
                     "G-code.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    // The printer's build plates, one JSON record per entry in the user's order with the default first,
    // and the name of the installed one. bed_type_z_offset is resolved from the two at every engine
    // config and is never a preset value.
    def = this->add("bed_types", coStrings);
    def->label = L("Build plates");
    def->tooltip = L("The build plates this printer has: a name and a Z offset each, in the order of the Build plate "
                     "dropdown. The first one is the default.");
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("bed_type", coString);
    def->label = L("Build plate");
    def->tooltip = L("Sets which of the printer's build plates is installed and its associated Z offset. Custom "
                     "G-code can use its name as bed_type.");
    // The name an empty list resolves to, so a preset with no list and a project saved from it agree
    def->set_default_value(new ConfigOptionString(kDefaultBedTypeName));

    def = this->add("bed_type_z_offset", coFloat);
    def->label = L("Build plate Z offset");
    def->tooltip = L("This is the Z offset of the installed build plate. preFlight adds it to every Z height in the "
                     "G-code.");
    def->sidetext = L("mm");
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("perimeter_generator", coEnum);
    def->label = L("Perimeter generator");
    def->category = L("Layers and Perimeters");
    def->tooltip = L(
        "Athena (Precise) produces precise perimeters with exact user-specified widths for maximum dimensional accuracy. "
        "Arachne (Variable) produces perimeters with variable extrusion width for better handling of thin walls and complex details. "
        "This setting also affects the Concentric infill.");
    def->set_enum<PerimeterGeneratorType>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{{"athena", L("Athena (Precise)")},
                                                                             {"arachne", L("Arachne (Variable)")}});
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Athena));

    def = this->add("wall_transition_length", coFloatOrPercent);
    def->label = L("Perimeter transition length");
    def->category = L("Advanced");
    def->tooltip = L(
        "When transitioning between different numbers of perimeters as the part becomes "
        "thinner, a certain amount of space is allotted to split or join the perimeter segments. "
        "If expressed as a percentage (for example 100%), it will be computed based on the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->mode = comExpert;
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(100, true));

    def = this->add("wall_transition_filter_deviation", coFloatOrPercent);
    def->label = L("Perimeter transition filter margin");
    def->category = L("Advanced");
    def->tooltip = L(
        "Prevent transitioning back and forth between one extra perimeter and one less. This "
        "margin extends the range of extrusion widths which follow to [Minimum perimeter width "
        "- margin, 2 * Minimum perimeter width + margin]. Increasing this margin "
        "reduces the number of transitions, which reduces the number of extrusion "
        "starts/stops and travel time. However, large extrusion width variation can lead to "
        "under- or overextrusion problems. "
        "If expressed as a percentage (for example 25%), it will be computed based on the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->mode = comExpert;
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(25, true));

    def = this->add("wall_transition_angle", coFloat);
    def->label = L("Perimeter transition angle");
    def->category = L("Advanced");
    def->tooltip = L("When to create transitions between even and odd numbers of perimeters. A wedge shape with"
                     " an angle greater than this setting will not have transitions and no perimeters will be "
                     "printed in the center to fill the remaining space. Reducing this setting reduces "
                     "the number and length of these center perimeters, but may leave gaps or overextrude.");
    def->sidetext = L("°");
    def->mode = comExpert;
    def->min = 1.;
    def->max = 59.;
    def->set_default_value(new ConfigOptionFloat(10.));

    def = this->add("wall_distribution_count", coInt);
    def->label = L("Perimeter distribution count");
    def->category = L("Advanced");
    def->tooltip = L("The number of perimeters, counted from the center, over which the variation needs to be "
                     "spread. Lower values mean that the outer perimeters don't change in width.");
    def->mode = comExpert;
    def->min = 1;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("min_feature_size", coFloatOrPercent);
    def->label = L("Minimum feature size");
    def->category = L("Advanced");
    def->tooltip = L(
        "Minimum thickness of thin features. Model features thinner than this value are not generated. "
        "If expressed as a percentage (for example 25%), it will be computed based on the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->mode = comExpert;
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(25, true));

    def = this->add("min_wall_length", coFloatOrPercent);
    def->label = L("Minimum wall length");
    def->category = L("Advanced");
    def->tooltip = L("A thin wall shorter than this is not printed. As a percentage it is measured against that wall's "
                     "own width. The default of 50% drops only the shortest stubs. Raise it to skip the short stubs "
                     "that cost travel time and drain nozzle pressure before a longer wall. The first and topmost "
                     "layers keep the default so their surfaces do not open gaps.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(50, true));

    def = this->add("min_bead_width", coFloatOrPercent);
    def->label = L("Minimum perimeter width");
    def->category = L("Advanced");
    def->tooltip = L(
        "Width of the perimeter that will replace thin features (according to the Minimum feature size) "
        "of the model. If the Minimum perimeter width is thinner than the thickness of the feature,"
        " the perimeter will become as thick as the feature itself. "
        "If expressed as a percentage (for example 85%), it will be computed based on the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->mode = comExpert;
    def->min = 0;
    def->set_default_value(new ConfigOptionFloatOrPercent(50, true));

    // Declare retract values for filament profile, overriding the printer's extruder profile.
    for (const char *opt_key :
         {// floats
          "retract_length", "retract_lift", "retract_lift_above", "retract_lift_below", "retract_speed",
          "travel_max_lift", "deretract_speed", "retract_restart_extra", "retract_before_travel",
          "retract_length_toolchange", "retract_restart_extra_toolchange",
          // bools
          "retract_layer_change", "wipe", "wipe_extend", "travel_lift_before_obstacle", "travel_ramping_lift",
          "wipe_length",
          // percents
          "retract_before_wipe", "travel_slope"})
    {
        auto it_opt = options.find(opt_key);
        assert(it_opt != options.end());
        def = this->add_nullable(std::string("filament_") + opt_key, it_opt->second.type);
        def->label = it_opt->second.label;
        def->full_label = it_opt->second.full_label;
        def->tooltip = it_opt->second.tooltip;
        def->sidetext = it_opt->second.sidetext;
        def->mode = it_opt->second.mode;
        switch (def->type)
        {
        case coFloats:
            def->set_default_value(new ConfigOptionFloatsNullable(
                static_cast<const ConfigOptionFloats *>(it_opt->second.default_value.get())->values));
            break;
        case coPercents:
            def->set_default_value(new ConfigOptionPercentsNullable(
                static_cast<const ConfigOptionPercents *>(it_opt->second.default_value.get())->values));
            break;
        case coBools:
            def->set_default_value(new ConfigOptionBoolsNullable(
                static_cast<const ConfigOptionBools *>(it_opt->second.default_value.get())->values));
            break;
        default:
            assert(false);
        }
    }

    // Declare values for filament profile, overriding printer's profile.
    for (const char *opt_key : {// Floats or Percents
                                "external_seam_gap_distance", "seam_gap_distance"})
    {
        auto it_opt = options.find(opt_key);
        assert(it_opt != options.end());

        switch (it_opt->second.type)
        {
        case coFloatOrPercent:
        {
            def = this->add_nullable(std::string("filament_") + opt_key, coFloatsOrPercents);
            break;
        }
        default:
        {
            assert(false);
            break;
        }
        }

        def->label = it_opt->second.label;
        def->full_label = it_opt->second.full_label;
        def->tooltip = it_opt->second.tooltip;
        def->sidetext = it_opt->second.sidetext;
        def->mode = it_opt->second.mode;

        switch (def->type)
        {
        case coFloatsOrPercents:
        {
            const auto &default_value = *static_cast<const ConfigOptionFloatOrPercent *>(
                it_opt->second.default_value.get());
            def->set_default_value(
                new ConfigOptionFloatsOrPercentsNullable{{default_value.value, default_value.percent}});
            break;
        }
        default:
        {
            assert(false);
            break;
        }
        }
    }
}

// Why each print-level FFF key is a property of the whole print. Every print, filament or printer
// key that is in neither PrintObjectConfig nor PrintRegionConfig gets one; the settings-spec check
// refuses a print-level key without.
void PrintConfigDef::init_scope_reasons()
{
    const auto set = [this](ScopeReason reason, std::initializer_list<const char *> keys)
    {
        for (const char *key : keys)
        {
            auto it = this->options.find(key);
            assert(it != this->options.end());
            if (it != this->options.end())
                it->second.scope_reason = reason;
        }
    };
    // One bed, one chamber, one skirt, one wipe tower, one arrangement
    set(ScopeReason::Plate, {"bed_temperature",
                             "chamber_temperature",
                             "chamber_minimal_temperature",
                             "first_layer_bed_temperature",
                             "bed_temperature_extruder",
                             "complete_objects",
                             "extruder_clearance_height",
                             "extruder_clearance_radius",
                             "colorprint_heights",
                             "draft_shield",
                             "min_skirt_length",
                             "skirt_distance",
                             "skirt_height",
                             "skirts",
                             "duplicate_distance",
                             "idle_temperature",
                             "ooze_prevention",
                             "standby_temperature_delta",
                             "wipe_tower",
                             "wipe_tower_acceleration",
                             "wipe_tower_width",
                             "wipe_tower_brim_width",
                             "wipe_tower_cone_angle",
                             "wipe_tower_extra_spacing",
                             "wipe_tower_extra_flow",
                             "wipe_tower_bridging",
                             "wipe_tower_extruder",
                             "wiping_volumes_matrix",
                             "wiping_volumes_use_custom_matrix",
                             "single_extruder_multi_material_priming",
                             "wipe_tower_no_sparse_layers"});
    // Firmware, hardware, per-extruder writer state, the machine's G-code blocks and identity
    set(ScopeReason::Machine, {"bed_shape",
                               "bed_custom_texture",
                               "bed_custom_model",
                               "extruder_colour",
                               "extruder_offset",
                               "extruder_type",
                               "fan_lowest_speed",
                               "fan_spinup_time",
                               "fan_spinup_response_type",
                               "max_layer_height",
                               "min_layer_height",
                               "max_print_height",
                               "nozzle_diameter",
                               "nozzle_high_flow",
                               "nozzles",
                               "nozzle",
                               "nozzle_hardened",
                               "nozzle_temperature_max",
                               "prefer_clockwise_movements",
                               "first_travel_combine_z",
                               "z_offset",
                               "bed_types",
                               "bed_type",
                               "bed_type_z_offset",
                               "autoemit_temperature_commands",
                               "extrusion_axis",
                               "gcode_flavor",
                               "use_firmware_retraction",
                               "use_relative_e_distances",
                               "use_volumetric_e",
                               "variable_layer_height",
                               "remaining_times",
                               "silent_mode",
                               "machine_limits_usage",
                               "machine_max_acceleration_x",
                               "machine_max_acceleration_y",
                               "machine_max_acceleration_z",
                               "machine_max_acceleration_e",
                               "machine_max_feedrate_x",
                               "machine_max_feedrate_y",
                               "machine_max_feedrate_z",
                               "machine_max_feedrate_e",
                               "machine_max_acceleration_extruding",
                               "machine_max_acceleration_retracting",
                               "machine_max_acceleration_travel",
                               "machine_max_jerk_x",
                               "machine_max_jerk_y",
                               "machine_max_jerk_z",
                               "machine_max_jerk_e",
                               "machine_min_travel_rate",
                               "machine_max_junction_deviation",
                               "machine_min_extruding_rate",
                               "machine_rrf_m566",
                               "machine_rrf_m201",
                               "machine_rrf_m203",
                               "machine_rrf_m204",
                               "machine_rrf_m207",
                               "machine_klipper_max_velocity",
                               "machine_klipper_max_accel",
                               "machine_klipper_square_corner_velocity",
                               "machine_klipper_minimum_cruise_ratio",
                               "machine_time_compensation",
                               "retract_before_travel",
                               "retract_layer_change",
                               "wipe",
                               "deretract_speed",
                               "travel_ramping_lift",
                               "travel_max_lift",
                               "travel_slope",
                               "travel_lift_before_obstacle",
                               "retract_before_wipe",
                               "wipe_extend",
                               "wipe_length",
                               "retract_length",
                               "retract_length_toolchange",
                               "retract_lift",
                               "retract_lift_above",
                               "retract_lift_below",
                               "retract_restart_extra",
                               "retract_restart_extra_toolchange",
                               "retract_speed",
                               "before_layer_gcode",
                               "between_objects_gcode",
                               "end_gcode",
                               "layer_gcode",
                               "start_gcode",
                               "toolchange_gcode",
                               "color_change_gcode",
                               "pause_print_gcode",
                               "template_custom_gcode",
                               "printer_model",
                               "printer_notes",
                               "host_type",
                               "print_host",
                               "printhost_apikey",
                               "printhost_cafile"});
    // A property of the filament, not of the part
    set(ScopeReason::Material, {"filament_colour",
                                "filament_transmission_distance",
                                "filament_diameter",
                                "filament_density",
                                "filament_type",
                                "filament_soluble",
                                "filament_abrasive",
                                "filament_cost",
                                "filament_spool_weight",
                                "filament_external_seam_gap_distance",
                                "filament_seam_gap_distance",
                                "filament_max_volumetric_flow",
                                "filament_max_volumetric_speed",
                                "filament_max_print_speed",
                                "filament_infill_max_speed",
                                "filament_infill_max_crossing_speed",
                                "filament_max_volumetric_flow_high_flow",
                                "filament_max_print_speed_high_flow",
                                "filament_infill_max_speed_high_flow",
                                "filament_infill_max_crossing_speed_high_flow",
                                "filament_notes",
                                "start_filament_gcode",
                                "end_filament_gcode",
                                "filament_retract_length",
                                "filament_retract_lift",
                                "filament_retract_lift_above",
                                "filament_retract_lift_below",
                                "filament_retract_speed",
                                "filament_deretract_speed",
                                "filament_retract_restart_extra",
                                "filament_retract_before_travel",
                                "filament_retract_layer_change",
                                "filament_wipe",
                                "filament_wipe_extend",
                                "filament_wipe_length",
                                "filament_retract_before_wipe",
                                "filament_travel_ramping_lift",
                                "filament_travel_max_lift",
                                "filament_travel_slope",
                                "filament_travel_lift_before_obstacle",
                                "filament_retract_length_toolchange",
                                "filament_retract_restart_extra_toolchange"});
    // One G-code file
    set(ScopeReason::File, {"notes",
                            "output_filename_format",
                            "post_process",
                            "thumbnails",
                            "thumbnails_format",
                            "binary_gcode",
                            "gcode_comments",
                            "gcode_label_objects",
                            "gcode_substitutions",
                            "custom_parameters_print",
                            "custom_parameters_printer",
                            "custom_parameters_filament",
                            "export_script_enabled",
                            "export_script",
                            "preprocessing_enabled_filament",
                            "preprocessing_enabled_print",
                            "preprocessing_enabled_printer",
                            "preprocessing_scripts_filament",
                            "preprocessing_scripts_print",
                            "preprocessing_scripts_printer",
                            "time_cost",
                            "currency_symbol"});
    // A whole-stream filter over the emitted sequence
    set(ScopeReason::Stream,
        {"max_volumetric_extrusion_rate_slope_positive", "max_volumetric_extrusion_rate_slope_negative"});
    // Travels connect objects
    set(ScopeReason::Travel, {"first_layer_travel_speed", "travel_acceleration", "travel_short_distance_acceleration",
                              "travel_speed", "travel_speed_z"});
    // Every object on a layer shares the layer time
    set(ScopeReason::LayerTime,
        {"cooling", "cooling_slowdown_logic", "cooling_perimeter_transition_distance", "fan_below_layer_time",
         "min_print_speed", "slowdown_below_layer_time", "dont_slow_down_outer_wall"});
    // Multi-material purge, ramming and tool-change plumbing
    set(ScopeReason::Mmu, {"filament_loading_speed",
                           "filament_loading_speed_start",
                           "filament_load_time",
                           "filament_unloading_speed",
                           "filament_unloading_speed_start",
                           "filament_toolchange_delay",
                           "filament_unload_time",
                           "filament_cooling_moves",
                           "filament_cooling_initial_speed",
                           "filament_cooling_final_speed",
                           "filament_minimal_purge_on_wipe_tower",
                           "filament_purge_multiplier",
                           "filament_ramming_parameters",
                           "filament_multitool_ramming",
                           "filament_multitool_ramming_volume",
                           "filament_multitool_ramming_flow",
                           "filament_stamping_loading_speed",
                           "filament_stamping_distance",
                           "single_extruder_multi_material",
                           "cooling_tube_retraction",
                           "cooling_tube_length",
                           "high_current_on_filament_swap",
                           "parking_pos_retraction",
                           "extra_loading_move",
                           "multimaterial_purging"});
    // Editing-time checks, switches and preset identity; nothing generated depends on them
    set(ScopeReason::Editor,
        {"nozzle_width_warning_min", "nozzle_width_warning_max", "print_nozzles", "automatic_extrusion_widths",
         "inherits", "compatible_printers", "compatible_printers_condition", "compatible_prints",
         "compatible_prints_condition", "printer_technology", "printer_vendor", "printer_variant", "filament_vendor",
         "default_print_profile", "default_filament_profile"});
    // Physically per object, parked behind named engine work
    set(ScopeReason::Engine,
        {"first_layer_height", "first_layer_temperature", "spiral_vase", "temperature", "extrusion_multiplier",
         "filament_enable_pressure_advance", "filament_pressure_advance", "filament_enable_pressure_advance_high_flow",
         "filament_pressure_advance_high_flow", "filament_shrinkage_compensation_x",
         "filament_shrinkage_compensation_y", "filament_shrinkage_compensation_z"});
    // The fan family, waits for the toolpath IR
    set(ScopeReason::Ir, {"bridge_fan_speed",
                          "enable_manual_fan_speeds",
                          "manual_fan_speed_external_perimeter",
                          "manual_fan_speed_internal_infill",
                          "manual_fan_speed_interlocking_perimeter",
                          "manual_fan_speed_ironing",
                          "manual_fan_speed_overhang_external_perimeter",
                          "manual_fan_speed_overhang_perimeter",
                          "manual_fan_speed_perimeter",
                          "manual_fan_speed_serpentine",
                          "manual_fan_speed_serpentine_overhang",
                          "manual_fan_speed_skirt",
                          "manual_fan_speed_solid_infill",
                          "manual_fan_speed_support_interface",
                          "manual_fan_speed_support_material",
                          "manual_fan_speed_top_solid_infill",
                          "enable_dynamic_fan_speeds",
                          "overhang_fan_speed_0",
                          "overhang_fan_speed_1",
                          "overhang_fan_speed_2",
                          "overhang_fan_speed_3",
                          "disable_fan_first_layers",
                          "fan_always_on",
                          "fan_spinup_bridge_infill",
                          "fan_spinup_overhang_external_perimeter",
                          "fan_spinup_overhang_perimeter",
                          "fan_spinup_serpentine_overhang",
                          "full_fan_speed_layer",
                          "max_fan_speed",
                          "min_fan_speed"});
}

void PrintConfigDef::init_extruder_option_keys()
{
    // ConfigOptionFloats, ConfigOptionPercents, ConfigOptionInts, ConfigOptionEnums, ConfigOptionPoints,
    // ConfigOptionBools, ConfigOptionStrings
    m_extruder_option_keys = {"nozzle_diameter",
                              "nozzle_width_warning_min",
                              "nozzle_width_warning_max",
                              "fan_lowest_speed",
                              "fan_spinup_time",
                              "fan_spinup_response_type",
                              "min_layer_height",
                              "max_layer_height",
                              "extruder_offset",
                              "retract_length",
                              "retract_lift",
                              "retract_lift_above",
                              "retract_lift_below",
                              "retract_speed",
                              "deretract_speed",
                              "retract_before_wipe",
                              "wipe_extend",
                              "wipe_length",
                              "retract_restart_extra",
                              "retract_before_travel",
                              "wipe",
                              "travel_slope",
                              "travel_max_lift",
                              "travel_ramping_lift",
                              "travel_lift_before_obstacle",
                              "retract_layer_change",
                              "retract_length_toolchange",
                              "retract_restart_extra_toolchange",
                              "extruder_colour",
                              "default_filament_profile",
                              "nozzle_high_flow",
                              "nozzle",
                              "nozzle_hardened",
                              "nozzle_temperature_max",
                              "extruder_type"};

    m_extruder_retract_keys = {"deretract_speed",
                               "retract_before_travel",
                               "retract_before_wipe",
                               "retract_layer_change",
                               "retract_length",
                               "retract_length_toolchange",
                               "retract_lift",
                               "retract_lift_above",
                               "retract_lift_below",
                               "retract_restart_extra",
                               "retract_restart_extra_toolchange",
                               "retract_speed",
                               "travel_lift_before_obstacle",
                               "travel_max_lift",
                               "travel_ramping_lift",
                               "travel_slope",
                               "wipe",
                               "wipe_extend",
                               "wipe_length"};
    assert(std::is_sorted(m_extruder_retract_keys.begin(), m_extruder_retract_keys.end()));

    m_extruder_assignment_keys = {"extruder",
                                  "perimeter_extruder",
                                  "infill_extruder",
                                  "solid_infill_extruder",
                                  "interlocking_perimeter_extruder",
                                  "support_material_extruder",
                                  "support_material_interface_extruder",
                                  "wipe_tower_extruder",
                                  "bed_temperature_extruder"};
}

// Ignore the following obsolete configuration keys:
static std::set<std::string> PrintConfigDef_ignore = {
    "clip_multipart_objects",
    "duplicate_x",
    "duplicate_y",
    "gcode_arcs",
    "multiply_x",
    "multiply_y",
    "support_material_tool",
    "acceleration",
    "adjust_overhang_flow",
    "standby_temperature",
    "scale",
    "rotate",
    "duplicate",
    "duplicate_grid",
    "start_perimeters_at_concave_points",
    "start_perimeters_at_non_overhang",
    "randomize_start",
    "seal_position",
    "vibration_limit",
    "bed_size",
    "print_center",
    "g0",
    "threads",
    "pressure_advance",
    "wipe_tower_per_color_wipe",
    "serial_port",
    "serial_speed",
    // Legacy option, renamed or removed.
    "fuzzy_skin_perimeter_mode",
    "fuzzy_skin_shape",
    // Legacy option, replaced by automatic calculation based on extrusion width.
    "wall_add_middle_threshold",
    "wall_split_middle_threshold",
    // Replaced by interlock_perimeter_overlap; older projects and profiles still carry it.
    "interlock_perimeter_strength",
    "gcode_binary",             // Introduced in 2.7.0-alpha1, removed in 2.7.1 (replaced by binary_gcode).
    "wiping_volumes_extruders", // Removed in 2.7.3-alpha1.
    "wipe_tower_x",
    "wipe_tower_y",
    "wipe_tower_rotation_angle",       // Removed in 2.9.0
    "support_points_minimal_distance", // End of the using in 2.9.1 (change algorithm for the support generator)
    // Gap fill removed; the classic perimeter generator is gone and Athena/Arachne absorb thin features.
    "gap_fill_speed",
    "gap_fill_enabled",
    "manual_fan_speed_gap_fill",
};

void PrintConfigDef::handle_legacy(t_config_option_key &opt_key, std::string &value)
{
    // handle legacy options
    if (opt_key == "extrusion_width_ratio" || opt_key == "bottom_layer_speed_ratio" ||
        opt_key == "first_layer_height_ratio")
    {
        boost::replace_first(opt_key, "_ratio", "");
        if (opt_key == "bottom_layer_speed")
            opt_key = "first_layer_speed";
        try
        {
            float v = boost::lexical_cast<float>(value);
            if (v != 0)
                value = boost::lexical_cast<std::string>(v * 100) + "%";
        }
        catch (boost::bad_lexical_cast &)
        {
            value = "0";
        }
    }
    else if (opt_key == "gcode_flavor")
    {
        if (value == "makerbot")
            value = "makerware";
        else if (value == "marlinfirmware")
            // Legacy: "marlinfirmware" flavor renamed to "marlin2".
            value = "marlin2";
    }
    else if (opt_key == "brim_type" && value == "no_brim")
    {
        // Legacy: no_brim replaced by painted (no painted points = no brim)
        value = "painted";
    }
    else if (opt_key == "support_material_style" && value == "tree")
    {
        // The legacy tree drawer is retired: the UI has offered grid, snug, organic and baobab for
        // some time, but the name map still accepted "tree" from a saved project and reached the old
        // drawer. Such a project loads as organic, which is what the tree style grew into, and the
        // load is counted so a migration that surprises someone can be seen rather than guessed at.
        DBG_COUNT_LOAD("SUPPORT_STYLE_TREE_MIGRATED");
        value = "organic";
    }
    else if (opt_key == "host_type" && (value == "mainsail" || value == "klipper"))
    {
        // Klipper is controlled via the Moonraker API; the "mainsail" web UI likewise sits on Moonraker.
        // Map both onto preFlight's "moonraker" host type (labeled "Klipper" in the UI).
        value = "moonraker";
    }
    else if (opt_key == "host_type" && value == "locallink")
    {
        // A legacy host-type value written by internal builds; it maps to the PrusaLink host type.
        value = "prusalink";
    }
    else if (opt_key == "fill_density" && value.find("%") == std::string::npos)
    {
        try
        {
            // fill_density is a percent (0-100). Legacy configurations stored it as a decimal (0-1).
            // Values > 1 are already percentages (modern configs omitting the % sign).
            // Values <= 1 are legacy decimals that need conversion.
            float v = boost::lexical_cast<float>(value);
            if (v > 0 && v <= 1)
                v *= 100;
            value = boost::lexical_cast<std::string>(v) + "%";
        }
        catch (boost::bad_lexical_cast &)
        {
        }
    }
    else if (opt_key == "randomize_start" && value == "1")
    {
        opt_key = "seam_position";
        value = "random";
    }
    else if (opt_key == "bed_size" && !value.empty())
    {
        opt_key = "bed_shape";
        ConfigOptionPoint p;
        p.deserialize(value, ForwardCompatibilitySubstitutionRule::Disable);
        std::ostringstream oss;
        oss << "0x0," << p.value(0) << "x0," << p.value(0) << "x" << p.value(1) << ",0x" << p.value(1);
        value = oss.str();
    }
    else if (opt_key == "support_material_pattern" && value == "pillars")
    {
        // The pillars pattern is not supported.
        value = "rectilinear";
    }
    else if (opt_key == "skirt_height" && value == "-1")
    {
        // skirt_height == -1 for draft shield is no longer accepted.
        // A new "draft_shield" enum config value is used instead.
        opt_key = "draft_shield";
        value = "enabled";
    }
    else if (opt_key == "draft_shield" && (value == "1" || value == "0"))
    {
        // Legacy: draft_shield converted from bool to enum.
        value = value == "1" ? "enabled" : "disabled";
    }
    else if (opt_key == "gcode_label_objects" && (value == "1" || value == "0"))
    {
        // Legacy bool form: 1 meant "octoprint" and 0 meant no labelling.
        value = value == "1" ? "octoprint" : "disabled";
    }
    else if (opt_key == "narrow_solid_infill_concentric")
    {
        opt_key = "narrow_to_athena";
    }
    else if (opt_key == "narrow_solid_infill_threshold")
    {
        opt_key = "narrow_to_athena_threshold";
    }
    else if (opt_key == "octoprint_host")
    {
        opt_key = "print_host";
    }
    else if (opt_key == "octoprint_cafile")
    {
        opt_key = "printhost_cafile";
    }
    else if (opt_key == "octoprint_apikey")
    {
        opt_key = "printhost_apikey";
    }
    else if (opt_key == "preset_name")
    {
        opt_key = "preset_names";
    }
    else if (opt_key == "min_wipe_length")
    {
        // Renamed; the per-extruder value carries over unchanged.
        DBG_COUNT_LOAD("MIN_WIPE_LENGTH_RENAMED");
        opt_key = "wipe_length";
    }
    else if (opt_key == "filament_shrinkage_compensation_xy")
    {
        // Key and value pass through: the definition is a shortcut that reads the value into the X and Y keys.
        DBG_COUNT_LOAD("SHRINKAGE_XY_SPLIT");
    }
    else if (opt_key == "print_nozzle_diameters" || opt_key == "print_high_flow_nozzle")
    {
        // Legacy tuned nozzle pin. A DynamicPrintConfig holds both keys and reads them into print_nozzles once the
        // whole config is loaded; a static config has nowhere to hold them, so here they are only removed.
        // Counts a pin with a value read by a config that cannot hold it for migration; an empty one loses nothing.
        if (value.find_first_not_of(" \t\r\n") != std::string::npos)
            DBG_COUNT_LOAD("TUNED_NOZZLE_LEGACY_PIN_DROPPED");
        opt_key = {};
        return;
    }
    else if (opt_key == "ensure_vertical_shell_thickness")
    {
        if (value == "1")
        {
            value = "enabled";
        }
        else if (value == "0")
        {
            value = "partial";
        }
        else if (const t_config_enum_values &enum_keys_map =
                     ConfigOptionEnum<EnsureVerticalShellThickness>::get_enum_values();
                 enum_keys_map.find(value) == enum_keys_map.end())
        {
            assert(value == "0" || value == "1");
            // Values other than 0/1 are replaced with "partial" for handling values from different slicers.
            value = "partial";
        }
    }

    // Legacy: "monotonous" infill renamed to "monotonic".
    if (value == "monotonous" &&
        (opt_key == "top_fill_pattern" || opt_key == "bottom_fill_pattern" || opt_key == "fill_pattern"))
        value = "monotonic";

    // Old configs have float values like "0", "0.1", "0.2" or marker values like "-0.5", "-1"
    // Convert to new enum values.
    // Positive values are actual gap distances and map to "custom". The distance itself is not
    // kept: the gap is support_material_contact_distance_custom as the config holds it, else its
    // default of 0.2 mm.
    if (opt_key == "support_material_contact_distance")
    {
        try
        {
            double v = boost::lexical_cast<double>(value);
            // Map old float/marker values to new enum keys
            if (v == 0.0)
                value = "no_gap";
            else if (v < -0.75)
                value = "full_layer"; // Old -1 marker
            else if (v < -0.25)
                value = "half_layer"; // Old -0.5 marker
            else if (v > 0.0)
                value = "custom"; // Positive values are actual gap distances
            else
                value = "no_gap"; // Small negative values near zero
        }
        catch (boost::bad_lexical_cast &)
        {
            // Value is already a string enum key, leave it as is
        }
    }

    // Old configs have float values like "0", "0.1", "0.2" - convert to new enum values
    if (opt_key == "support_material_bottom_contact_distance")
    {
        try
        {
            double v = boost::lexical_cast<double>(value);
            // Map old float values to new enum keys
            if (v <= 0.05)
                value = "no_gap";
            else if (v <= 0.15)
                value = "half_layer"; // Approximate - will be recalculated based on layer height
            else
                value = "full_layer"; // Approximate - will be recalculated based on layer height
        }
        catch (boost::bad_lexical_cast &)
        {
            // Value is already a string enum key, leave it as is
        }
    }

    // Legacy: seam_notch (bool) replaced by seam_type (enum)
    if (opt_key == "seam_notch")
    {
        opt_key = "seam_type";
        value = (value == "1" || value == "true") ? "niptuck" : "regular";
    }

    // External slicers leave an *_extrusion_width field blank when it is driven
    // by a sibling setting preFlight lacks (extrusion-spacing). An empty string cannot deserialize and would
    // abort the whole bundle import, so normalize a blank/whitespace value to "0" (auto). Scoped to the
    // extrusion-width family specifically (where 0 means "auto / derive from nozzle"); other blank numerics
    // are left to fail loudly, since a blank elsewhere is corruption rather than an intentional "auto".
    if (value.find_first_not_of(" \t") == std::string::npos && boost::ends_with(opt_key, "extrusion_width"))
    {
        if (const ConfigOptionDef *od = print_config_def.get(opt_key); od != nullptr && od->type == coFloatOrPercent)
            value = "0";
    }

    if (PrintConfigDef_ignore.find(opt_key) != PrintConfigDef_ignore.end())
    {
        opt_key = {};
        return;
    }

    if (!print_config_def.has(opt_key))
    {
        opt_key = {};
        return;
    }
}

namespace
{

// The option a config laid over base ends with: its own when it carries the key, else base's
const ConfigOption *option_over(const ConfigBase &config, const ConfigBase &base, const char *key)
{
    const ConfigOption *own = config.option(key);
    return own != nullptr ? own : base.option(key);
}

template<typename T>
const T *option_over(const ConfigBase &config, const ConfigBase &base, const char *key)
{
    const T *own = config.option<T>(key);
    return own != nullptr ? own : base.option<T>(key);
}

// Raises the load counters by the numbers a hold moved to a limit, one count per number
void count_loaded_held(const HeldNumbers &held)
{
    for (size_t i = 0; i < held.below_min; ++i)
        DBG_COUNT_LOAD("LOADED_VALUE_BELOW_MIN");
    for (size_t i = 0; i < held.above_max; ++i)
        DBG_COUNT_LOAD("LOADED_VALUE_ABOVE_MAX");
}

// The keys whose "shrinks to" values the whole-config step converts before they are held
bool is_shrinkage_key(const t_config_option_key &opt_key)
{
    return opt_key == "filament_shrinkage_compensation_x" || opt_key == "filament_shrinkage_compensation_y" ||
           opt_key == "filament_shrinkage_compensation_z";
}

// Lists a changed loaded value in the load's substitutions, under the rules that report substitutions
void record_loaded_held(const ConfigOptionDef &def, const std::string &loaded, const ConfigOption &option,
                        ConfigSubstitutionContext &substitutions)
{
    if (substitutions.rule != ForwardCompatibilitySubstitutionRule::Enable &&
        substitutions.rule != ForwardCompatibilitySubstitutionRule::EnableSystemSilent)
        return;
    ConfigSubstitution record;
    record.opt_def = &def;
    record.old_value = loaded;
    record.new_value = ConfigOptionUniquePtr(option.clone());
    substitutions.substitutions.emplace_back(std::move(record));
}

// The keys of the machine limit rows: every list of floats whose key starts with machine_max_ or machine_min_, found
// once from the definitions
const std::set<t_config_option_key> &machine_limit_row_keys()
{
    static const std::set<t_config_option_key> keys = []
    {
        std::set<t_config_option_key> out;
        for (const auto &[key, def] : print_config_def.options)
            if (def.type == coFloats &&
                (boost::starts_with(key, "machine_max_") || boost::starts_with(key, "machine_min_")))
                out.insert(key);
        return out;
    }();
    return keys;
}

// Gives a machine limit row that holds no value the values of its definition's default, so that no reader meets an
// empty row, which it would read past its end. Returns whether it did.
bool fill_empty_machine_limit(const t_config_option_key &opt_key, const ConfigOptionDef &def, ConfigOption &option)
{
    auto *row = dynamic_cast<ConfigOptionFloats *>(&option);
    if (row == nullptr || !row->values.empty() || !def.default_value || machine_limit_row_keys().count(opt_key) == 0)
        return false;
    row->set(def.default_value.get());
    return true;
}

} // namespace

void DynamicPrintConfig::hold_loaded_option(const t_config_option_key &opt_key, const ConfigOptionDef &def,
                                            const std::string &loaded, ConfigOption &option,
                                            ConfigSubstitutionContext &substitutions)
{
    if (fill_empty_machine_limit(opt_key, def, option))
    {
        DBG_COUNT_LOAD("LOADED_MACHINE_LIMIT_EMPTY");
        BOOST_LOG_TRIVIAL(warning) << "Loaded " << opt_key << " = " << loaded
                                   << " holds no value and takes its default: " << option.serialize();
        record_loaded_held(def, loaded, option, substitutions);
        return;
    }
    if (!declares_min(def) && !declares_max(def))
        return;
    // A hold here would come before the conversion, which tests the loaded value
    if (is_shrinkage_key(opt_key))
        return;
    if (opt_key == "bridge_flow_ratio" && option.type() == coFloat && !option.nullable())
    {
        // A ratio above 20 and up to 200 was written as a percent. The ratio is read back through its
        // serialized form, so the value in memory is the value a save and a reload give.
        const double ratio = static_cast<const ConfigOptionFloat &>(option).value;
        if (ratio > 20. && ratio <= 200.)
        {
            const ConfigOptionFloat percent(ratio / 100.);
            option.deserialize(percent.serialize());
            DBG_COUNT_LOAD("LOADED_BRIDGE_FLOW_AS_PERCENT");
            BOOST_LOG_TRIVIAL(warning) << "Loaded " << opt_key << " = " << loaded
                                       << " read as a percent: " << option.serialize();
            record_loaded_held(def, loaded, option, substitutions);
            return;
        }
    }
    if (opt_key == "seam_notch_angle" && option.type() == coFloat && !option.nullable() && def.default_value)
    {
        // Above its maximum the angle is no corner threshold any more: the option's default stands in for it. A
        // value within the tolerance of the maximum takes the maximum below, as every number does.
        const double angle = static_cast<const ConfigOptionFloat &>(option).value;
        if (const RangedNumber held = hold_to_range(def, angle);
            held.range == NumberRange::Outside && angle > held.value)
        {
            option.set(def.default_value.get());
            DBG_COUNT_LOAD("LOADED_SEAM_NOTCH_ANGLE_TO_DEFAULT");
            BOOST_LOG_TRIVIAL(warning) << "Loaded " << opt_key << " = " << loaded
                                       << " lies above its maximum and takes its default: " << option.serialize();
            record_loaded_held(def, loaded, option, substitutions);
            return;
        }
    }
    const HeldNumbers held = hold_option_to_range(def, option);
    count_loaded_held(held);
    if (held.any())
        BOOST_LOG_TRIVIAL(warning) << "Loaded " << opt_key << " = " << loaded
                                   << " held to its range: " << option.serialize();
    // A value within the tolerance of its limit takes the limit without a report
    if (held.outside > 0)
        record_loaded_held(def, loaded, option, substitutions);
}

void PrintConfigDef::hold_loaded_config(DynamicPrintConfig &config, ConfigSubstitutionContext &substitutions)
{
    // Judged on the config as loaded: a file that does not hold both settings is left as it is
    const ConfigOption *flavor = config.option("gcode_flavor");
    ConfigOption *usage = config.option("machine_limits_usage");
    if (flavor == nullptr || usage == nullptr)
        return;
    const auto stored_usage = static_cast<MachineLimitsUsage>(usage->getInt());
    const MachineLimitsUsage kept_usage = machine_limits_usage_for(static_cast<GCodeFlavor>(flavor->getInt()),
                                                                   stored_usage);
    if (kept_usage == stored_usage)
        return;
    const std::string stored_text = usage->serialize();
    usage->setInt(static_cast<int>(kept_usage));
    DBG_COUNT_LOAD("LOADED_MACHINE_LIMITS_EMIT_SWITCHED");
    BOOST_LOG_TRIVIAL(warning) << "Loaded machine_limits_usage = " << stored_text
                               << " is not kept with gcode_flavor = " << flavor->serialize()
                               << " and takes: " << usage->serialize();
    // Kept for a caller that saves the file again; no rule lists it
    ConfigSubstitution record;
    record.opt_def = print_config_def.get("machine_limits_usage");
    record.old_value = stored_text;
    record.new_value = ConfigOptionUniquePtr(usage->clone());
    substitutions.quiet.emplace_back(std::move(record));
}

namespace
{

// A control byte a saved text cannot carry: a text read on Windows ends at 0x1A, a C string at 0x00, and the others
// have no use in a setting. Tab is kept, and the writer escapes line feed and carriage return.
bool is_unsavable_text_byte(char c)
{
    const unsigned char byte = static_cast<unsigned char>(c);
    return (byte < 0x20 && byte != '\t' && byte != '\n' && byte != '\r') || byte == 0x7F;
}

// Removes those bytes and returns how many it removed
size_t remove_unsavable_bytes(std::string &text)
{
    const size_t before = text.size();
    text.erase(std::remove_if(text.begin(), text.end(), is_unsavable_text_byte), text.end());
    return before - text.size();
}

// A number the writer refuses: one that is not finite, nil aside
bool is_unsavable_number(double value, bool nullable)
{
    return !std::isfinite(value) && !(nullable && std::isnan(value));
}

// The text of a number as the writer would give it, with nan, inf or -inf for one it refuses
std::string number_text(double value, bool nullable, bool percent)
{
    if (std::isnan(value))
        return nullable ? "nil" : "nan";
    if (std::isinf(value))
        return value > 0 ? "inf" : "-inf";
    std::ostringstream ss;
    ss << value;
    return ss.str() + (percent ? "%" : "");
}

// The element of the setting's default at the index, or the default's first, or 0 without a default
double default_number_at(const ConfigOptionDef *def, size_t idx)
{
    const ConfigOption *dflt = def != nullptr ? def->default_value.get() : nullptr;
    if (dflt == nullptr)
        return 0.;
    if (const auto *numbers = dynamic_cast<const ConfigOptionVector<double> *>(dflt))
        return numbers->values.empty() ? 0. : numbers->values[idx < numbers->values.size() ? idx : 0];
    if (const auto *numbers = dynamic_cast<const ConfigOptionVector<FloatOrPercent> *>(dflt))
        return numbers->values.empty() ? 0. : numbers->values[idx < numbers->values.size() ? idx : 0].value;
    if (dflt->type() == coFloat)
        return dflt->getFloat();
    return 0.;
}

bool default_percent_at(const ConfigOptionDef *def, size_t idx)
{
    const ConfigOption *dflt = def != nullptr ? def->default_value.get() : nullptr;
    if (const auto *numbers = dynamic_cast<const ConfigOptionVector<FloatOrPercent> *>(dflt))
        return !numbers->values.empty() && numbers->values[idx < numbers->values.size() ? idx : 0].percent;
    return false;
}

} // namespace

size_t DynamicPrintConfig::repair_for_saving(ConfigSubstitutions &listed)
{
    size_t changed = 0;
    for (const t_config_option_key &key : this->keys())
    {
        ConfigOption *option = this->optptr(key);
        if (option == nullptr)
            continue;
        const ConfigOptionDef *def = this->def() != nullptr ? this->def()->get(key) : nullptr;
        const bool nullable = option->nullable();

        // Texts
        size_t removed = 0;
        if (option->type() == coString)
            removed = remove_unsavable_bytes(static_cast<ConfigOptionString *>(option)->value);
        else if (option->type() == coStrings)
            for (std::string &text : static_cast<ConfigOptionStrings *>(option)->values)
                removed += remove_unsavable_bytes(text);
        if (removed > 0)
        {
            ++changed;
            DBG_COUNT_LOAD("PROFILE_TEXT_REPAIRED");
            BOOST_LOG_TRIVIAL(warning) << "Profile store: PROFILE_TEXT_REPAIRED key=" << key << " removed=" << removed;
            continue;
        }

        // Numbers the writer refuses take the setting's default. The text before is built first, element by
        // element, as the writer would give it.
        std::string before;
        bool repaired = false;
        // The single number, nullable or not
        double *single = nullptr;
        if (option->type() == coFloat)
        {
            if (auto *number = dynamic_cast<ConfigOptionFloat *>(option))
                single = &number->value;
            else if (auto *number_or_nil = dynamic_cast<ConfigOptionFloatNullable *>(option))
                single = &number_or_nil->value;
        }
        auto *numbers = option->type() == coFloats || option->type() == coPercents
                            ? dynamic_cast<ConfigOptionVector<double> *>(option)
                            : nullptr;
        auto *numbers_or_percents = option->type() == coFloatsOrPercents
                                        ? dynamic_cast<ConfigOptionVector<FloatOrPercent> *>(option)
                                        : nullptr;
        if (single != nullptr && is_unsavable_number(*single, nullable))
        {
            before = number_text(*single, nullable, false);
            *single = default_number_at(def, 0);
            repaired = true;
        }
        else if (numbers != nullptr &&
                 std::any_of(numbers->values.begin(), numbers->values.end(),
                             [nullable](double value) { return is_unsavable_number(value, nullable); }))
        {
            const bool percent = option->type() == coPercents;
            for (size_t idx = 0; idx < numbers->values.size(); ++idx)
            {
                double &value = numbers->values[idx];
                before += (idx == 0 ? "" : ",") + number_text(value, nullable, percent);
                if (is_unsavable_number(value, nullable))
                    value = default_number_at(def, idx);
            }
            repaired = true;
        }
        else if (numbers_or_percents != nullptr &&
                 std::any_of(numbers_or_percents->values.begin(), numbers_or_percents->values.end(),
                             [nullable](const FloatOrPercent &value)
                             { return is_unsavable_number(value.value, nullable); }))
        {
            for (size_t idx = 0; idx < numbers_or_percents->values.size(); ++idx)
            {
                FloatOrPercent &value = numbers_or_percents->values[idx];
                before += (idx == 0 ? "" : ",") + number_text(value.value, nullable, value.percent);
                if (is_unsavable_number(value.value, nullable))
                    value = {default_number_at(def, idx), default_percent_at(def, idx)};
            }
            repaired = true;
        }
        if (!repaired)
            continue;
        ++changed;
        DBG_COUNT_LOAD("PROFILE_NUMBER_REPAIRED");
        BOOST_LOG_TRIVIAL(warning) << "Profile store: PROFILE_NUMBER_REPAIRED key=" << key;
        if (def != nullptr)
        {
            ConfigSubstitution record;
            record.opt_def = def;
            record.old_value = std::move(before);
            record.new_value = ConfigOptionUniquePtr(option->clone());
            listed.emplace_back(std::move(record));
        }
    }
    return changed;
}

namespace
{

// A number or a list of numbers, whose changed saved text the read-back lists
bool is_number_option(ConfigOptionType type)
{
    switch (type)
    {
    case coFloat:
    case coFloats:
    case coInt:
    case coInts:
    case coPercent:
    case coPercents:
    case coFloatOrPercent:
    case coFloatsOrPercents:
        return true;
    default:
        return false;
    }
}

// Counts a refused read-back and logs its fixed phrase, with the key when there is one. An exception's own text is
// never logged: the loader's message can hold a setting's whole text.
bool refuse_read_back(const char *reason, const std::string &key)
{
    try
    {
        DBG_COUNT_LOAD("SAVED_TEXT_RELOAD_REFUSED");
        if (key.empty())
            BOOST_LOG_TRIVIAL(error) << "Profile read-back: SAVED_TEXT_RELOAD_REFUSED reason=" << reason;
        else
            BOOST_LOG_TRIVIAL(error) << "Profile read-back: SAVED_TEXT_RELOAD_REFUSED reason=" << reason
                                     << " key=" << key;
    }
    catch (...)
    {
        // A count or a log line that throws leaves the refusal as it is
    }
    return false;
}

} // namespace

bool DynamicPrintConfig::reload_from_saved_text(ConfigSubstitutions &listed)
{
    try
    {
        // Each value's saved text before; a value with none is refused before anything is written
        std::map<t_config_option_key, std::string> before;
        for (const t_config_option_key &key : this->keys())
        {
            const ConfigOption *option = this->option(key);
            if (option == nullptr)
                continue;
            std::string text;
            try
            {
                text = option->serialize();
            }
            catch (...)
            {
                return refuse_read_back("no_saved_text", key);
            }
            before.emplace(key, std::move(text));
        }

        // The text a save writes, read by the load into a new config
        std::ostringstream saved;
        this->write_ini(saved);
        DynamicPrintConfig loaded;
        ConfigSubstitutions records;
        try
        {
            records = loaded.load_from_ini_string(saved.str(), ForwardCompatibilitySubstitutionRule::Enable);
        }
        catch (...)
        {
            return refuse_read_back("text_does_not_load", std::string());
        }

        // Each number whose saved text the load changed without listing it: a shrinkage the whole-config step
        // converted or held, a value the legacy step rewrote, a number held within the tolerance of its limit
        std::set<t_config_option_key> listed_by_load;
        for (const ConfigSubstitution &record : records)
            if (record.opt_def != nullptr)
                listed_by_load.insert(record.opt_def->opt_key);
        ConfigSubstitutions changed;
        for (const t_config_option_key &key : loaded.keys())
        {
            const auto it = before.find(key);
            const ConfigOption *option = loaded.option(key);
            if (it == before.end() || option == nullptr || !is_number_option(option->type()) ||
                listed_by_load.count(key) > 0 || option->serialize() == it->second)
                continue;
            const ConfigOptionDef *def = this->def()->get(key);
            if (def == nullptr)
                continue;
            ConfigSubstitution record;
            record.opt_def = def;
            record.old_value = it->second;
            record.new_value = ConfigOptionUniquePtr(option->clone());
            changed.emplace_back(std::move(record));
        }

        // Nothing has changed until here. With the room reserved, the moves below cannot throw.
        listed.reserve(listed.size() + records.size() + changed.size());
        for (ConfigSubstitution &record : records)
            listed.emplace_back(std::move(record));
        for (ConfigSubstitution &record : changed)
            listed.emplace_back(std::move(record));
        *this = std::move(loaded);
        return true;
    }
    catch (...)
    {
        // Any other failure leaves the config and the list as they were, as a text that does not load does
        return refuse_read_back("text_does_not_load", std::string());
    }
}

std::string DynamicPrintConfig::opt_saved_text(const t_config_option_key &opt_key) const
{
    if (opt_key == "z_offset")
        if (const std::optional<double> copy = z_offset_copy(*this); copy.has_value())
            return ConfigOptionFloat(*copy).serialize();
    return ConfigBase::opt_saved_text(opt_key);
}

// Called after a config is loaded as a whole.
// Perform composite conversions, for example merging multiple keys into one key.
// Don't convert single options here, implement such conversion in PrintConfigDef::handle_legacy() instead.
void PrintConfigDef::handle_legacy_composite(DynamicPrintConfig &config)
{
    PrintConfigDef::handle_legacy_composite(config, DynamicPrintConfig());
}

void PrintConfigDef::handle_legacy_composite(DynamicPrintConfig &config, const ConfigBase &base)
{
    if (config.has("thumbnails"))
    {
        std::string extention;
        if (const ConfigOption *format_option = option_over(config, base, "thumbnails_format");
            format_option != nullptr)
        {
            if (const ConfigOptionDef *opt = config.def()->get("thumbnails_format"))
            {
                auto label = opt->enum_def->enum_to_label(format_option->getInt());
                if (label.has_value())
                    extention = *label;
            }
        }

        std::string thumbnails_str = config.opt_string("thumbnails");
        auto [thumbnails_list, errors] = GCodeThumbnails::make_and_check_thumbnail_list(thumbnails_str, extention);

        // An unknown or malformed thumbnail entry must not reject the whole preset. Keep the profile
        // loadable; the problem is surfaced as a non-blocking warning at slice time. Only normalize the
        // stored value when it is fully valid, so the user's original text is preserved on error.
        if (errors == enum_bitmask<ThumbnailError>() && !thumbnails_list.empty())
        {
            const auto &extentions = ConfigOptionEnum<GCodeThumbnailsFormat>::get_enum_names();
            thumbnails_str.clear();
            for (const auto &[ext, size] : thumbnails_list)
                thumbnails_str += format("%1%x%2%/%3%, ", size.x(), size.y(), extentions[int(ext)]);
            thumbnails_str.resize(thumbnails_str.length() - 2);

            config.set_key_value("thumbnails", new ConfigOptionString(thumbnails_str));
        }
    }

    // Auto-correct Orca-format shrinkage values. Orca uses "shrinks to X%" (e.g. 99.67%),
    // preFlight uses "shrinks by X%" (e.g. 0.33%). Values above 10% are physically
    // unrealistic and almost certainly imported without conversion. Invert them.
    for (const char *key : {"filament_shrinkage_compensation_x", "filament_shrinkage_compensation_y",
                            "filament_shrinkage_compensation_z"})
    {
        if (auto *opt = config.opt<ConfigOptionPercents>(key))
        {
            bool changed = false;
            for (double &v : opt->values)
            {
                if (v > 10.0)
                {
                    v = 100.0 - v;
                    changed = true;
                }
            }
            if (changed)
                BOOST_LOG_TRIVIAL(warning) << "Auto-converted Orca-format shrinkage value for " << key;
            // The converted value takes its range here, as every other loaded number takes it when it is read
            if (const ConfigOptionDef *def = config.def()->get(key); def != nullptr)
            {
                const HeldNumbers held = hold_option_to_range(*def, *opt);
                count_loaded_held(held);
                if (held.any())
                    BOOST_LOG_TRIVIAL(warning) << "Loaded " << key << " held to its range: " << opt->serialize();
            }
        }
    }

    if (config.has("wiping_volumes_matrix") && option_over(config, base, "wiping_volumes_use_custom_matrix") == nullptr)
    {
        // A configuration that predates wiping_volumes_use_custom_matrix, where the wiping_volumes_matrix was always
        // used. The key selects between that matrix and defaults derived from the config: a matrix that holds only
        // the old default values (zeros on the diagonal and 140 otherwise) switches to the derived defaults.
        std::vector<double> matrix = config.opt<ConfigOptionFloats>("wiping_volumes_matrix")->values;
        int num_of_extruders = int(std::sqrt(matrix.size()) + 0.5);
        int i = -1;
        bool custom = false;
        for (int j = 0; j < int(matrix.size()); ++j)
        {
            if (j % num_of_extruders == 0)
                ++i;
            if (i != j % num_of_extruders && !is_approx(matrix[j], 140.))
            {
                custom = true;
                break;
            }
        }
        config.set_key_value("wiping_volumes_use_custom_matrix", new ConfigOptionBool(custom));
    }

    // A row whose keys base carries is closed: base's values stand
    PrintConfigDef::handle_legacy_overhang_roles(config, PrintConfigDef::overhang_roles_gate(&base));

    // The legacy tuned nozzle pin held by DynamicPrintConfig::handle_legacy, read into print_nozzles so a profile
    // pinned to one nozzle still warns on another. A pin the file also carries in the current form keeps that form,
    // and so does a pin base carries in that form; the second case is counted when the legacy pin names a nozzle.
    // Taken here, so a second pass over the same config reads nothing.
    if (const std::unique_ptr<DynamicPrintConfig::LegacyNozzlePin> legacy = std::move(config.m_legacy_nozzle_pin);
        legacy != nullptr)
    {
        const LegacyPinNozzles pin = legacy_pin_tuned_nozzles(legacy->diameters.value_or(std::string()),
                                                              legacy->high_flow.value_or(std::string()));
        const ConfigOptionStrings *current = option_over<ConfigOptionStrings>(config, base, "print_nozzles");
        if (current == nullptr || current->values.empty())
        {
            for (size_t i = 0; i < pin.rejected; ++i)
                DBG_COUNT_LOAD("TUNED_NOZZLE_LEGACY_PIN_VALUE_REJECTED");
            if (!pin.nozzles.empty())
            {
                config.set_key_value("print_nozzles", new ConfigOptionStrings(serialize_nozzles(pin.nozzles)));
                DBG_COUNT_LOAD("TUNED_NOZZLE_LEGACY_PIN_MIGRATED");
            }
        }
        else if (config.option("print_nozzles") == nullptr && !pin.nozzles.empty())
            DBG_COUNT_LOAD("TUNED_NOZZLE_LEGACY_PIN_BASE_KEPT");
    }

    // Beside the config's own build plate list, z_offset holds the installed plate's offset for versions without
    // lists. It is set to 0 here, on every file, so the offset is never added twice. A z_offset that is not that copy
    // is counted and the plate's offset prints; the file is not rewritten.
    if (ConfigOptionFloat *z_offset = config.option<ConfigOptionFloat>("z_offset"); z_offset != nullptr)
    {
        const double as_read = z_offset->value;
        const ConfigOptionString *installed = option_over<ConfigOptionString>(config, base, "bed_type");
        const std::string_view installed_name = installed != nullptr ? std::string_view(installed->value)
                                                                     : std::string_view();
        const ZOffsetBesideList beside = zero_z_offset_beside_list(config, installed_name);
        if (beside.not_the_copy)
        {
            DBG_COUNT_LOAD("Z_OFFSET_COPY_MISMATCH");
            // The first plate prints, where a version without lists prints at the copy
            if (beside.installed_missing)
            {
                DBG_COUNT_LOAD("Z_OFFSET_COPY_OF_MISSING_BED_TYPE");
                const BedType first =
                    parse_bed_types(config.option<ConfigOptionStrings>("bed_types")->values).types.front();
                const ConfigOptionString *printer = config.option<ConfigOptionString>("printer_settings_id");
                BOOST_LOG_TRIVIAL(warning)
                    << "Z offset copy beside a build plate list"
                    << (printer != nullptr && !printer->value.empty() ? " of printer \"" + printer->value + "\""
                                                                      : std::string())
                    << ": the installed build plate \"" << std::string(installed_name) << "\" is not in the list, so \""
                    << first.name << "\" at " << first.z_offset << " mm prints instead of the copy " << as_read
                    << " mm";
            }
        }
    }
}

void DynamicPrintConfig::handle_legacy(t_config_option_key &opt_key, std::string &value) const
{
    // The legacy tuned nozzle pin's two keys are read together (handle_legacy_composite), so each is held as written
    if (opt_key == "print_nozzle_diameters" || opt_key == "print_high_flow_nozzle")
    {
        if (m_legacy_nozzle_pin == nullptr)
            m_legacy_nozzle_pin = std::make_unique<LegacyNozzlePin>();
        if (opt_key == "print_nozzle_diameters")
            m_legacy_nozzle_pin->diameters = value;
        else
            m_legacy_nozzle_pin->high_flow = value;
        opt_key = {};
        return;
    }
    PrintConfigDef::handle_legacy(opt_key, value);
}

namespace
{

// Both overhang perimeter speeds take the bridge speed as an absolute value, which is what the
// overhanging walls printed at before they had settings of their own
void write_overhang_speeds_from_bridge(DynamicPrintConfig &out, double bridge_speed)
{
    out.set_key_value("overhang_perimeter_speed", new ConfigOptionFloatOrPercent(bridge_speed, false));
    out.set_key_value("overhang_external_perimeter_speed", new ConfigOptionFloatOrPercent(bridge_speed, false));
}

// Both overhang perimeter accelerations take the bridge acceleration as it is: a 0 there already sent
// the overhanging walls to their wall's acceleration, which is what 0 means in the new keys
void write_overhang_accelerations_from_bridge(DynamicPrintConfig &out, double bridge_acceleration)
{
    out.set_key_value("overhang_perimeter_acceleration", new ConfigOptionFloat(bridge_acceleration));
    out.set_key_value("overhang_external_perimeter_acceleration", new ConfigOptionFloat(bridge_acceleration));
}

bool lacks_overhang_speeds(const ConfigBase &config)
{
    return config.option("overhang_perimeter_speed") == nullptr &&
           config.option("overhang_external_perimeter_speed") == nullptr;
}

bool lacks_overhang_accelerations(const ConfigBase &config)
{
    return config.option("overhang_perimeter_acceleration") == nullptr &&
           config.option("overhang_external_perimeter_acceleration") == nullptr;
}

bool lacks_overhang_external_fan(const ConfigBase &config)
{
    return config.option("manual_fan_speed_overhang_external_perimeter") == nullptr;
}

bool lacks_overhang_external_spinup(const ConfigBase &config)
{
    return config.option("fan_spinup_overhang_external_perimeter") == nullptr;
}

// The external overhang row takes a copy of the inner one, every extruder's value: one row served both
// wall kinds before the external row existed
void copy_overhang_row(const ConfigBase &config, DynamicPrintConfig &out, const char *inner_key,
                       const char *external_key)
{
    if (const ConfigOption *inner = config.option(inner_key); inner != nullptr)
        out.set_key_value(external_key, inner->clone());
}

// The dynamic overhang speed bands, the inner set and the external set, band by band
constexpr const char *inner_overhang_band_keys[] = {"overhang_speed_0", "overhang_speed_1", "overhang_speed_2",
                                                    "overhang_speed_3"};
constexpr const char *external_overhang_band_keys[] = {"external_overhang_speed_0", "external_overhang_speed_1",
                                                       "external_overhang_speed_2", "external_overhang_speed_3"};

bool lacks_external_overhang_bands(const ConfigBase &config)
{
    for (const char *key : external_overhang_band_keys)
        if (config.option(key) != nullptr)
            return false;
    return true;
}

// Each external band the config lacks takes a copy of its inner band as written, mm/s or %: one set of
// bands served both wall kinds before the external set existed. A band the config lacks on the inner
// side, or already carries on the external side, is left as it is.
void copy_overhang_bands(const ConfigBase &config, DynamicPrintConfig &out, bool only_missing)
{
    for (size_t band = 0; band < std::size(inner_overhang_band_keys); ++band)
        if (!only_missing || config.option(external_overhang_band_keys[band]) == nullptr)
            copy_overhang_row(config, out, inner_overhang_band_keys[band], external_overhang_band_keys[band]);
}

// One count per row a config took, each row on its own counter, so every loader counts on the same rows
void count_overhang_rows(const ConfigBase &writes)
{
    if (writes.option("overhang_perimeter_speed") != nullptr)
        DBG_COUNT_LOAD("OVERHANG_SPEED_FROM_BRIDGE");
    if (writes.option("overhang_perimeter_acceleration") != nullptr)
        DBG_COUNT_LOAD("OVERHANG_ACCEL_FROM_BRIDGE");
    if (writes.option("manual_fan_speed_overhang_external_perimeter") != nullptr)
        DBG_COUNT_LOAD("OVERHANG_FAN_FROM_OVERHANG");
    if (writes.option("fan_spinup_overhang_external_perimeter") != nullptr)
        DBG_COUNT_LOAD("OVERHANG_SPINUP_FROM_OVERHANG");
    if (!lacks_external_overhang_bands(writes))
        DBG_COUNT_LOAD("OVERHANG_BANDS_TO_EXTERNAL");
    if (writes.option("external_seam_gap_distance") != nullptr)
        DBG_COUNT_LOAD("SEAM_GAP_EXTERNAL_FROM_INNER");
    if (writes.option("filament_external_seam_gap_distance") != nullptr)
        DBG_COUNT_LOAD("SEAM_GAP_FILAMENT_EXTERNAL_FROM_INNER");
}

bool lacks_external_seam_gap(const ConfigBase &config)
{
    return config.option("external_seam_gap_distance") == nullptr;
}

// The external seam gap and its filament override, each copied as written from the seam gap that served
// every loop before the outer wall had one of its own (every extruder's override, nil kept nil)
void copy_seam_gap_rows(const ConfigBase &config, DynamicPrintConfig &out)
{
    if (lacks_external_seam_gap(config))
        copy_overhang_row(config, out, "seam_gap_distance", "external_seam_gap_distance");
    if (config.option("filament_external_seam_gap_distance") == nullptr)
        copy_overhang_row(config, out, "filament_seam_gap_distance", "filament_external_seam_gap_distance");
}

// How many seam gap rows the config would take that the gate closed
size_t withheld_seam_gap_rows(const ConfigBase &config, const PrintConfigDef::OverhangRolesGate &gate)
{
    if (gate.seam_gap)
        return 0;
    DynamicPrintConfig would_write;
    copy_seam_gap_rows(config, would_write);
    return would_write.keys().size();
}

// The upgrade's rows, each opened or closed by the gate
DynamicPrintConfig legacy_overhang_rows(const ConfigBase &config, const PrintConfigDef::OverhangRolesGate &gate)
{
    DynamicPrintConfig out;
    if (gate.speed && lacks_overhang_speeds(config))
        if (const auto *bridge = config.option<ConfigOptionFloat>("bridge_speed"); bridge != nullptr)
            write_overhang_speeds_from_bridge(out, bridge->value);
    if (gate.accel && lacks_overhang_accelerations(config))
        if (const auto *bridge = config.option<ConfigOptionFloat>("bridge_acceleration"); bridge != nullptr)
            write_overhang_accelerations_from_bridge(out, bridge->value);
    if (gate.fan && lacks_overhang_external_fan(config))
        copy_overhang_row(config, out, "manual_fan_speed_overhang_perimeter",
                          "manual_fan_speed_overhang_external_perimeter");
    if (gate.spinup && lacks_overhang_external_spinup(config))
        copy_overhang_row(config, out, "fan_spinup_overhang_perimeter", "fan_spinup_overhang_external_perimeter");
    if (gate.bands)
        copy_overhang_bands(config, out, true);
    if (gate.seam_gap)
        copy_seam_gap_rows(config, out);
    return out;
}

} // namespace

DynamicPrintConfig PrintConfigDef::legacy_overhang_roles(const ConfigBase &config)
{
    return legacy_overhang_rows(config, OverhangRolesGate{});
}

bool PrintConfigDef::handle_legacy_overhang_roles(DynamicPrintConfig &config)
{
    const DynamicPrintConfig writes = legacy_overhang_roles(config);
    if (writes.empty())
        return false;
    config.apply(writes);
    count_overhang_rows(writes);
    return true;
}

PrintConfigDef::OverhangRolesGate PrintConfigDef::overhang_roles_gate(const ConfigBase *project_config_as_read)
{
    OverhangRolesGate gate;
    if (project_config_as_read != nullptr)
    {
        gate.speed = lacks_overhang_speeds(*project_config_as_read);
        gate.accel = lacks_overhang_accelerations(*project_config_as_read);
        gate.fan = lacks_overhang_external_fan(*project_config_as_read);
        gate.spinup = lacks_overhang_external_spinup(*project_config_as_read);
        gate.bands = lacks_external_overhang_bands(*project_config_as_read);
        gate.seam_gap = lacks_external_seam_gap(*project_config_as_read);
    }
    return gate;
}

bool PrintConfigDef::handle_legacy_overhang_roles(ModelConfig &config, const OverhangRolesGate &gate)
{
    // A partial config's seam gap row is closed by the project config of its file
    for (size_t i = withheld_seam_gap_rows(config.get(), gate); i > 0; --i)
        DBG_COUNT_LOAD("SEAM_GAP_EXTERNAL_WITHHELD_PROJECT");
    const DynamicPrintConfig writes = legacy_overhang_rows(config.get(), gate);
    if (writes.empty())
        return false;
    config.apply(writes);
    count_overhang_rows(writes);
    return true;
}

bool PrintConfigDef::handle_legacy_overhang_roles(DynamicPrintConfig &config, const OverhangRolesGate &gate)
{
    // A whole config's seam gap row is closed by the config it is laid over
    for (size_t i = withheld_seam_gap_rows(config, gate); i > 0; --i)
        DBG_COUNT_LOAD("SEAM_GAP_EXTERNAL_WITHHELD_BASE");
    const DynamicPrintConfig writes = legacy_overhang_rows(config, gate);
    if (writes.empty())
        return false;
    config.apply(writes);
    count_overhang_rows(writes);
    return true;
}

void PrintConfigDef::overhang_roles_from_bridge(DynamicPrintConfig &config)
{
    DynamicPrintConfig writes;
    if (const auto *bridge = config.option<ConfigOptionFloat>("bridge_speed"); bridge != nullptr)
        write_overhang_speeds_from_bridge(writes, bridge->value);
    if (const auto *bridge = config.option<ConfigOptionFloat>("bridge_acceleration"); bridge != nullptr)
        write_overhang_accelerations_from_bridge(writes, bridge->value);
    if (writes.empty())
        return;
    config.apply(writes);
    count_overhang_rows(writes);
}

void PrintConfigDef::overhang_bands_to_external(DynamicPrintConfig &config)
{
    DynamicPrintConfig writes;
    copy_overhang_bands(config, writes, false);
    if (writes.empty())
        return;
    config.apply(writes);
    count_overhang_rows(writes);
}

const PrintConfigDef print_config_def;

DynamicPrintConfig DynamicPrintConfig::full_print_config()
{
    return DynamicPrintConfig((const PrintRegionConfig &) FullPrintConfig::defaults());
}

DynamicPrintConfig::DynamicPrintConfig(const StaticPrintConfig &rhs) : DynamicConfig(rhs, rhs.keys_ref()) {}

DynamicPrintConfig *DynamicPrintConfig::new_from_defaults_keys(const std::vector<std::string> &keys)
{
    auto *out = new DynamicPrintConfig();
    out->apply_only(FullPrintConfig::defaults(), keys);
    return out;
}

double min_object_distance(const ConfigBase &cfg)
{
    double ret = 0.;

    {
        auto ecr_opt = cfg.option<ConfigOptionFloat>("extruder_clearance_radius");
        auto dd_opt = cfg.option<ConfigOptionFloat>("duplicate_distance");
        auto co_opt = cfg.option<ConfigOptionBool>("complete_objects");

        if (!ecr_opt || !dd_opt || !co_opt)
            ret = 0.;
        else
        {
            // min object distance is max(duplicate_distance, clearance_radius)
            ret = (co_opt->value && ecr_opt->value > dd_opt->value) ? ecr_opt->value : dd_opt->value;
        }
    }

    return ret;
}

namespace
{

// A per-extruder option a config is about to change, seeded with base's values when the config lacks it, so the
// change keeps base's extruder count
template<typename T>
T *option_seeded_from(DynamicPrintConfig &config, const ConfigBase &base, const char *key)
{
    if (!config.has(key))
        if (const auto *under = dynamic_cast<const T *>(base.option(key)); under != nullptr)
            config.set_key_value(key, under->clone());
    return config.opt<T>(key, true);
}

} // namespace

void DynamicPrintConfig::normalize_fdm()
{
    this->normalize_fdm(DynamicPrintConfig());
}

void DynamicPrintConfig::normalize_fdm(const ConfigBase &base)
{
    if (this->has("extruder"))
    {
        int extruder = this->option("extruder")->getInt();
        this->erase("extruder");
        if (extruder != 0)
        {
            if (!this->has("infill_extruder"))
                this->option("infill_extruder", true)->setInt(extruder);
            if (!this->has("perimeter_extruder"))
                this->option("perimeter_extruder", true)->setInt(extruder);
            // Don't propagate the current extruder to support.
            // For non-soluble supports, the default "0" extruder means to use the active extruder,
            // for soluble supports one certainly does not want to set the extruder to non-soluble.
            // if (!this->has("support_material_extruder"))
            //     this->option("support_material_extruder", true)->setInt(extruder);
            // if (!this->has("support_material_interface_extruder"))
            //     this->option("support_material_interface_extruder", true)->setInt(extruder);
        }
    }

    // A sparse config (a CLI delta, an object's override set) carries no extruder count; the
    // extruder indices are validated once the full config is assembled.
    if (this->has("wipe_tower_extruder") && this->has("nozzle_diameter"))
    {
        // If invalid, replace with 0.
        int extruder = this->opt<ConfigOptionInt>("wipe_tower_extruder")->value;
        int num_extruders = this->opt<ConfigOptionFloats>("nozzle_diameter")->size();
        if (extruder < 0 || extruder > num_extruders)
            this->option("wipe_tower_extruder")->setInt(0);
    }

    if (!this->has("solid_infill_extruder") && this->has("infill_extruder"))
        this->option("solid_infill_extruder", true)->setInt(this->option("infill_extruder")->getInt());

    if (!this->has("interlocking_perimeter_extruder") && this->has("perimeter_extruder"))
        this->option("interlocking_perimeter_extruder", true)->setInt(this->option("perimeter_extruder")->getInt());

    if (this->has("bed_temperature_extruder") && this->has("nozzle_diameter"))
    {
        const size_t num_extruders = this->opt<ConfigOptionFloats>("nozzle_diameter")->size();
        const int extruder = this->opt<ConfigOptionInt>("bed_temperature_extruder")->value;

        // Replace invalid values with 0.
        if (extruder < 0 || size_t(extruder) > num_extruders)
        {
            this->option("bed_temperature_extruder")->setInt(0);
        }
    }

    if (this->has("spiral_vase") && this->opt<ConfigOptionBool>("spiral_vase", true)->value)
    {
        {
            // this should be actually done only on the spiral layers instead of all
            auto *opt = option_seeded_from<ConfigOptionBools>(*this, base, "retract_layer_change");
            opt->values.assign(opt->values.size(), false); // set all values to false
            // Disable retract on layer change also for filament overrides.
            auto *opt_n = option_seeded_from<ConfigOptionBoolsNullable>(*this, base, "filament_retract_layer_change");
            opt_n->values.assign(opt_n->values.size(), false); // Set all values to false.
        }
        {
            this->opt<ConfigOptionInt>("perimeters", true)->value = 1;
            this->opt<ConfigOptionInt>("top_solid_layers", true)->value = 0;
            this->opt<ConfigOptionPercent>("fill_density", true)->value = 0;
        }
    }

    if (auto *opt_gcode_resolution = this->opt<ConfigOptionFloat>("gcode_resolution", false); opt_gcode_resolution)
        // Resolution will be above 1um.
        opt_gcode_resolution->value = std::max(opt_gcode_resolution->value, 0.001);

    if (auto *opt_min_bead_width = this->opt<ConfigOptionFloat>("min_bead_width", false); opt_min_bead_width)
        opt_min_bead_width->value = std::max(opt_min_bead_width->value, 0.001);
    if (auto *opt_wall_transition_length = this->opt<ConfigOptionFloat>("wall_transition_length", false);
        opt_wall_transition_length)
        opt_wall_transition_length->value = std::max(opt_wall_transition_length->value, 0.001);

    // A machine limit row the config holds with no value takes its default, wherever the config came from
    for (const t_config_option_key &key : machine_limit_row_keys())
        if (ConfigOption *row = this->option(key); row != nullptr)
            if (const ConfigOptionDef *def = print_config_def.get(key);
                def != nullptr && fill_empty_machine_limit(key, *def, *row))
                DBG_COUNT_LOAD("MACHINE_LIMIT_EMPTY_FILLED");
}

void DynamicPrintConfig::set_num_extruders(unsigned int num_extruders)
{
    const auto &defaults = FullPrintConfig::defaults();
    for (const std::string &key : print_config_def.extruder_option_keys())
    {
        if (key == "default_filament_profile")
            // Don't resize this field, as it is presented to the user at the "Dependencies" page of the Printer profile and we don't want to present
            // empty fields there, if not defined by the system profile.
            continue;
        auto *opt = this->option(key, false);
        assert(opt != nullptr);
        assert(opt->is_vector());
        if (opt != nullptr && opt->is_vector())
            static_cast<ConfigOptionVectorBase *>(opt)->resize(num_extruders, defaults.option(key));
    }
}

size_t DynamicPrintConfig::reset_extruders_above(size_t extruder_count)
{
    size_t reset = 0;
    for (const std::string &key : print_config_def.extruder_assignment_keys())
    {
        auto *opt = this->option<ConfigOptionInt>(key);
        if (opt == nullptr || opt->value <= int(extruder_count))
            continue;
        const ConfigOptionDef *def = print_config_def.get(key);
        const auto *def_value = def != nullptr ? dynamic_cast<const ConfigOptionInt *>(def->default_value.get())
                                               : nullptr;
        opt->value = def_value != nullptr ? def_value->value : 0;
        DBG_COUNT_LOAD("EXTRUDER_ASSIGNMENT_RESET");
        ++reset;
    }
    return reset;
}

size_t DynamicPrintConfig::erase_extruders_above(size_t extruder_count)
{
    size_t erased = 0;
    for (const std::string &key : print_config_def.extruder_assignment_keys())
        if (const auto *opt = this->option<ConfigOptionInt>(key); opt != nullptr && opt->value > int(extruder_count))
        {
            this->erase(key);
            ++erased;
        }
    return erased;
}

size_t ModelConfig::reset_extruders_above(size_t extruder_count)
{
    size_t reset = 0;
    for (const std::string &key : print_config_def.extruder_assignment_keys())
    {
        const auto *opt = m_data.option<ConfigOptionInt>(key);
        if (opt == nullptr || opt->value <= int(extruder_count))
            continue;
        if (key == "extruder")
            m_data.set_key_value(key, new ConfigOptionInt(0));
        else
            m_data.erase(key);
        DBG_COUNT_LOAD("EXTRUDER_ASSIGNMENT_RESET");
        ++reset;
    }
    if (reset > 0)
        this->touch();
    return reset;
}

bool ModelConfig::has_extruders_above(size_t extruder_count) const
{
    for (const std::string &key : print_config_def.extruder_assignment_keys())
        if (const auto *opt = m_data.option<ConfigOptionInt>(key); opt != nullptr && opt->value > int(extruder_count))
            return true;
    return false;
}

std::string DynamicPrintConfig::validate()
{
    // Full print config is initialized from the defaults.
    const ConfigOption *opt = this->option("printer_technology", false);
    auto printer_technology = (opt == nullptr) ? ptFFF
                                               : static_cast<PrinterTechnology>(
                                                     dynamic_cast<const ConfigOptionEnumGeneric *>(opt)->value);
    if (printer_technology != ptFFF)
    {
        // preFlight prints FFF only. A config asking for another technology is counted and read as
        // FFF rather than refused, so an old project still opens and slices; printer_technology keeps
        // its definition and its SLA enum value so the rejected value can be named here.
        DBG_COUNT_LOAD("PRINTER_TECHNOLOGY_SLA_REJECTED");
        this->option<ConfigOptionEnum<PrinterTechnology>>("printer_technology", true)->value = ptFFF;
    }

    FullPrintConfig fpc;
    fpc.apply(*this, true);
    // Verify this print options through the FullPrintConfig.
    return Luminary::validate(fpc);
}

// Whether a floating point value lies outside an option's limits. Each limit is read both as its float and as the
// decimal its definition wrote, and a value is out of range only when it is outside both readings: a value set to
// a written limit such as 0.1 passes, and every value the float reading accepts is still accepted.
static bool float_outside_limits(double value, const ConfigOptionDef &optdef)
{
    const LimitVerdict verdict = limit_verdict(value, optdef.min, optdef.max);
    if (verdict == LimitVerdict::InsideDecimalOnly)
        DBG_COUNT_LOAD("CONFIG_LIMIT_DECIMAL_READ");
    return verdict == LimitVerdict::Outside;
}

// A number as a message shows it: a whole number without decimals, any other with the fewest significant digits
// (six at least) that read back as the same number, so a value just past a limit never prints as the limit. The
// decimal separator is a point in every language.
static std::string number_text(double value)
{
    if (std::abs(value) < 1e15 && value == std::floor(value))
        return std::to_string((long long) value);
    std::string text;
    for (int precision = 6; precision <= 17; ++precision)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(precision) << value;
        text = out.str();
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        double read = 0.;
        if (in >> read && read == value)
            break;
    }
    return text;
}

// A setting by the name the user sees
static std::string setting_name(const ConfigOptionDef &def)
{
    return I18N::translate(def.full_label.empty() ? def.label : def.full_label);
}

// Callers show the returned message to the user as it is, so each message is translated here.
std::string validate(const FullPrintConfig &cfg)
{
    // --layer-height
    if (cfg.get_abs_value("layer_height") <= 0)
        return _u8L("Layer height must be above 0.");
    if (fabs(fmod(cfg.get_abs_value("layer_height"), SCALING_FACTOR)) > 1e-4)
        return _u8L("Layer height must be a multiple of the print resolution.");

    // --first-layer-height
    if (cfg.first_layer_height.value <= 0)
        return _u8L("First layer height must be above 0.");

    // --filament-diameter
    for (double fd : cfg.filament_diameter.values)
        if (fd < 1)
            return _u8L("Filament diameter must be at least 1 mm.");

    // --nozzle-diameter
    for (double nd : cfg.nozzle_diameter.values)
        if (nd < 0.005)
            return _u8L("Nozzle diameter must be at least 0.005 mm.");

    // --perimeters
    if (cfg.perimeters.value < 0)
        return _u8L("Perimeters cannot be negative.");

    // --solid-layers
    if (cfg.top_solid_layers < 0)
        return _u8L("Top solid layers cannot be negative.");
    if (cfg.bottom_solid_layers < 0)
        return _u8L("Bottom solid layers cannot be negative.");

    if (cfg.use_firmware_retraction.value && cfg.gcode_flavor.value != gcfSmoothie &&
        cfg.gcode_flavor.value != gcfRapid && cfg.gcode_flavor.value != gcfRepRapSprinter &&
        cfg.gcode_flavor.value != gcfRepRapFirmware && cfg.gcode_flavor.value != gcfMarlinLegacy &&
        cfg.gcode_flavor.value != gcfMarlinFirmware && cfg.gcode_flavor.value != gcfMachinekit &&
        cfg.gcode_flavor.value != gcfRepetier && cfg.gcode_flavor.value != gcfKlipper)
        return _u8L("Firmware retraction is only supported by oozeBot Rapid, Marlin, Klipper, Smoothie, "
                    "RepRapFirmware, Repetier and Machinekit firmware.");

    if (cfg.use_firmware_retraction.value)
        for (unsigned char wipe : cfg.wipe.values)
            if (wipe)
                return _u8L("Firmware retraction cannot be used with Wipe while retracting.");

    // --gcode-flavor
    if (!print_config_def.get("gcode_flavor")->has_enum_value(cfg.gcode_flavor.serialize()))
        return _u8L("G-code flavor is set to a value this version of preFlight does not recognize.");

    // --fill-pattern
    if (!print_config_def.get("fill_pattern")->has_enum_value(cfg.fill_pattern.serialize()))
        return _u8L("Sparse fill pattern is set to a value this version of preFlight does not recognize.");

    // --top-fill-pattern
    if (!print_config_def.get("top_fill_pattern")->has_enum_value(cfg.top_fill_pattern.serialize()))
        return _u8L("Top solid fill pattern is set to a value this version of preFlight does not recognize.");

    // --bottom-fill-pattern
    if (!print_config_def.get("bottom_fill_pattern")->has_enum_value(cfg.bottom_fill_pattern.serialize()))
        return _u8L("Bottom solid fill pattern is set to a value this version of preFlight does not recognize.");

    // --fill-density
    if (fabs(cfg.fill_density.value - 100.) < EPSILON &&
        !print_config_def.get("top_fill_pattern")->has_enum_value(cfg.fill_pattern.serialize()))
        return _u8L("The selected fill pattern is not supposed to work at 100% density");

    // --infill-every-layers
    if (cfg.infill_every_layers < 1)
        return _u8L("Combine infill every n layers must be at least 1.");

    // --skirt-height
    if (cfg.skirt_height < 0)
        return _u8L("Skirt height cannot be negative.");

    // --bridge-flow-ratio
    if (cfg.bridge_flow_ratio <= 0)
        return _u8L("Bridge flow ratio must be above 0.");

    // extruder clearance
    if (cfg.extruder_clearance_radius <= 0)
        return _u8L("Extruder clearance radius must be above 0.");
    if (cfg.extruder_clearance_height <= 0)
        return _u8L("Extruder clearance height must be above 0.");

    // --extrusion-multiplier
    for (double em : cfg.extrusion_multiplier.values)
        if (em <= 0)
            return _u8L("Extrusion multiplier must be above 0.");

    // The following test was commented out.
    // The backend should now handle this case correctly. I.e., zero default_acceleration behaves as if all others
    // were zero too. This is now consistent with what the UI said would happen.
    // The UI already grays the fields out, there is no more reason to reject it here. This function validates the
    // config before exporting, leaving this check in would mean that config would be rejected before export
    // (although both the UI and the backend handle it).
    // --default-acceleration
    //if ((cfg.perimeter_acceleration != 0. || cfg.infill_acceleration != 0. || cfg.bridge_acceleration != 0. || cfg.first_layer_acceleration != 0.) &&
    //    cfg.default_acceleration == 0.)
    //    return "Invalid zero value for --default-acceleration when using other acceleration settings";

    // --spiral-vase
    if (cfg.spiral_vase)
    {
        // Note that we might want to have more than one perimeter on the bottom
        // solid layers.
        if (cfg.perimeters > 1)
            return _u8L("Can't make more than one perimeter when spiral vase mode is enabled");
        else if (cfg.perimeters < 1)
            return _u8L("Can't make less than one perimeter when spiral vase mode is enabled");
        if (cfg.fill_density > 0)
            return _u8L("Spiral vase mode can only print hollow objects, so you need to set Fill density to 0");
        if (cfg.top_solid_layers > 0)
            return _u8L("Spiral vase mode is not compatible with top solid layers");
        if (cfg.support_material)
            return _u8L("Spiral vase mode is not compatible with support material");
    }

    // extrusion widths
    {
        double max_nozzle_diameter = 0.;
        for (double dmr : cfg.nozzle_diameter.values)
            max_nozzle_diameter = std::max(max_nozzle_diameter, dmr);
        // Each width with the name the extrusion width question uses for it
        const std::pair<const char *, const char *> widths[] = {
            {"external_perimeter_extrusion_width", L("External perimeter extrusion width")},
            {"perimeter_extrusion_width", L("Perimeter extrusion width")},
            {"infill_extrusion_width", L("Infill extrusion width")},
            {"solid_infill_extrusion_width", L("Solid infill extrusion width")},
            {"top_infill_extrusion_width", L("Top infill extrusion width")},
            {"support_material_extrusion_width", L("Support material extrusion width")},
            {"first_layer_extrusion_width", L("First layer extrusion width")}};
        for (const auto &[key, name] : widths)
        {
            const double width = cfg.get_abs_value(key, max_nozzle_diameter);
            if (width > 10. * max_nozzle_diameter)
                // TRN %1% = an extrusion width setting, %2% = its width, %3% = the largest nozzle diameter
                return format(_u8L("%1% is set to %2% mm, which is more than 10 times the nozzle diameter of %3% mm."),
                              I18N::translate(name), number_text(width), number_text(max_nozzle_diameter));
        }
    }

    // Out of range validation of numeric values.
    for (const std::string &opt_key : cfg.keys())
    {
        const ConfigOption *opt = cfg.optptr(opt_key);
        assert(opt != nullptr);
        const ConfigOptionDef *optdef = print_config_def.get(opt_key);
        assert(optdef != nullptr);

        if (opt->nullable() && opt->is_nil())
        {
            // Do not check nil values
            continue;
        }

        bool out_of_range = false;
        // Which limit the value is past, and the value as the message shows it
        bool below = false;
        std::string shown;
        // A percentage's value and limit show the percent sign
        const bool percent = opt->type() == coPercent || opt->type() == coPercents;
        switch (opt->type())
        {
        case coFloat:
        case coPercent:
        case coFloatOrPercent:
        {
            auto *fopt = static_cast<const ConfigOptionFloat *>(opt);
            out_of_range = float_outside_limits(fopt->value, *optdef);
            below = fopt->value < optdef->min;
            const bool value_percent = percent || (opt->type() == coFloatOrPercent &&
                                                   static_cast<const ConfigOptionFloatOrPercent *>(opt)->percent);
            shown = number_text(fopt->value) + (value_percent ? "%" : "");
            break;
        }
        case coFloats:
        case coPercents:
        {
            const auto *vec = static_cast<const ConfigOptionVector<double> *>(opt);
            for (size_t i = 0; i < vec->size(); ++i)
            {
                if (vec->is_nil(i))
                    continue;
                double v = vec->values[i];
                if (float_outside_limits(v, *optdef))
                {
                    out_of_range = true;
                    below = v < optdef->min;
                    shown = number_text(v) + (percent ? "%" : "");
                    break;
                }
            }
            break;
        }
        case coInt:
        {
            auto *iopt = static_cast<const ConfigOptionInt *>(opt);
            out_of_range = iopt->value < optdef->min || iopt->value > optdef->max;
            below = iopt->value < optdef->min;
            shown = std::to_string(iopt->value);
            break;
        }
        case coInts:
        {
            const auto *vec = static_cast<const ConfigOptionVector<int> *>(opt);
            for (size_t i = 0; i < vec->size(); ++i)
            {
                if (vec->is_nil(i))
                    continue;
                int v = vec->values[i];
                if (v < optdef->min || v > optdef->max)
                {
                    out_of_range = true;
                    below = v < optdef->min;
                    shown = std::to_string(v);
                    break;
                }
            }
            break;
        }
        default:;
        }
        if (out_of_range)
        {
            const std::string limit = number_text(decimal_limit(below ? optdef->min : optdef->max)) +
                                      (percent ? "%" : "");
            return below ? format(_u8L("%1% is set to %2%, which is below the minimum of %3%."), setting_name(*optdef),
                                  shown, limit)
                         : format(_u8L("%1% is set to %2%, which is above the maximum of %3%."), setting_name(*optdef),
                                  shown, limit);
        }
    }

    // The configuration is valid.
    return "";
}

// Declare and initialize static caches of StaticPrintConfig derived classes.
#define PRINT_CONFIG_CACHE_ELEMENT_DEFINITION(r, data, CLASS_NAME) \
    StaticPrintConfig::StaticCache<class Luminary::CLASS_NAME> BOOST_PP_CAT(CLASS_NAME::s_cache_, CLASS_NAME);
#define PRINT_CONFIG_CACHE_ELEMENT_INITIALIZATION(r, data, CLASS_NAME) Luminary::CLASS_NAME::initialize_cache();
#define PRINT_CONFIG_CACHE_INITIALIZE(CLASSES_SEQ)                                                                                                 \
    BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CACHE_ELEMENT_DEFINITION, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_SEQ))                                            \
    int print_config_static_initializer()                                                                                                          \
    {                                                                                                                                              \
        /* Putting a trace here to avoid the compiler to optimize out this function. */                                                            \
        /*BOOST_LOG_TRIVIAL(trace) << "Initializing StaticPrintConfigs";*/                                                                         \
        /* Tamas: alternative solution through a static volatile int. Boost log pollutes stdout and prevents tests from generating clean output */ \
        static volatile int ret = 1;                                                                                                               \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CACHE_ELEMENT_INITIALIZATION, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_SEQ))                                    \
        return ret;                                                                                                                                \
    }
PRINT_CONFIG_CACHE_INITIALIZE((PrintObjectConfig, PrintRegionConfig, MachineEnvelopeConfig, GCodeConfig, PrintConfig,
                               FullPrintConfig))
static int print_config_static_initialized = print_config_static_initializer();

CLIInputConfigDef::CLIInputConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("load", coStrings);
    def->label = L("Load config file");
    def->tooltip = L(
        "Load configuration from the specified file. It can be used more than once to load options from multiple files.");

    def = this->add("printer-profile", coString);
    def->label = ("Printer preset name");
    def->tooltip = ("Name of the printer preset used for slicing.");
    def->set_default_value(new ConfigOptionString());

    def = this->add("print-profile", coString);
    def->label = ("Print preset name");
    def->tooltip = ("Name of the print preset used for slicing.");
    def->set_default_value(new ConfigOptionString());

    def = this->add("material-profile", coStrings);
    def->label = ("Material preset name(s)");
    def->tooltip = ("Name(s) of the filament preset(s) used for slicing.");
    def->set_default_value(new ConfigOptionStrings());

    // The calibration options: a calibration file is read by its own reader, and the plate is the test it builds
    def = this->add("calibration", coString);
    def->label = L("Calibration file");
    def->tooltip = L("Load a calibration file and run an action on it, such as --export-gcode. An action is required, "
                     "and no other input file is allowed.");

    def = this->add("cal_set", coStrings);
    def->label = L("Calibration value");
    def->tooltip = L("Set one field of the calibration test as if it were typed into the window: "
                     "--cal-set <parameter>=<value>. Use flow_limit for Max flow, flow_floor for Min flow and rotation "
                     "for Rotation. It can be given more than once. Needs --calibration.");

    def = this->add("cal_variant", coString);
    def->label = L("Calibration variant");
    def->tooltip = L("Choose a variant of the calibration test by its id. Needs --calibration.");

    def = this->add("cal_extruder", coInt);
    def->label = L("Calibration extruder");
    def->tooltip = L("Choose the extruder the calibration test prints with, counted from 1. Needs --calibration.");
    def->min = 1;

    // The firmware build a calibration test with a Firmware cornering choice is set for
    def = this->add("cal_build", coString);
    // TRN: The label of the console option --cal-build. Firmware cornering is the label of a choice in the
    // calibration window.
    def->label = L("Calibration firmware cornering");
    // TRN: The help of the console option --cal-build. junction_deviation, classic_jerk and --calibration are typed
    // as they are and are not translated.
    def->tooltip = L("Sets Firmware cornering for the calibration test. Use junction_deviation or classic_jerk. "
                     "Without it, Firmware cornering follows your printer settings. Needs --calibration.");

    def = this->add("fixtures", coString);
    def->label = L("Calibration fixtures folder");
    def->tooltip = L("The folder with the machine fixtures that --check-calibration uses to run each calibration "
                     "file's self-tests.");
}

CLIActionsConfigDef::CLIActionsConfigDef()
{
    ConfigOptionDef *def;

    // doesn't need any aditional input

    def = this->add("help", coBool);
    def->label = L("Help");
    def->tooltip = L("Show this help.");
    def->cli = "help|h";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("help_fff", coBool);
    def->label = L("Help (FFF options)");
    def->tooltip = L("Show the full list of print/G-code configuration options.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("query-printer-models", coBool);
    def->label = ("Get list of printer models");
    def->tooltip = ("Get list of installed printer models into JSON.\n"
                    "Note:\n"
                    "To print out JSON into file use 'output' option.\n"
                    "To specify configuration folder use 'datadir' option.");

    // needs a --printer-profile input

    def = this->add("query-print-filament-profiles", coBool);
    def->label = ("Get list of print profiles and filament profiles for the selected printer profile");
    def->tooltip = ("Get list of print profiles and filament profiles for the selected 'printer-profile' into JSON.\n"
                    "Note:\n"
                    "To print out JSON into file use 'output' option.\n"
                    "To specify configuration folder use 'datadir' option.");

    // needs nothing or input just one *.gcode file

    def = this->add("gcodeviewer", coBool);
    def->label = L("G-code viewer");
    def->tooltip = L("Visualize an already sliced and saved G-code");
    def->cli = "gcodeviewer";
    def->set_default_value(new ConfigOptionBool(false));

    // needs a configuration input

    def = this->add("save", coString);
    def->label = L("Save config file");
    def->tooltip = L("Save configuration to the specified file.");
    def->set_default_value(new ConfigOptionString());

    // needs a model to process this actions

    def = this->add("info", coBool);
    def->label = L("Output Model Info");
    def->tooltip = L("Write information about the model to the console.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("export_obj", coBool);
    def->label = L("Export OBJ");
    def->tooltip = L("Export the model(s) as OBJ.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("export_stl", coBool);
    def->label = L("Export STL");
    def->tooltip = L("Export the model(s) as STL.");
    def->set_default_value(new ConfigOptionBool(false));

    // needs model and configuration

    def = this->add("export_3mf", coBool);
    def->label = L("Export 3MF");
    def->tooltip = L("Export the model(s) as 3MF.");
    def->set_default_value(new ConfigOptionBool(false));

    //! slice/export_gcode is the same action
    //! May be merged into one action "slice_and_export"

    def = this->add("slice", coBool);
    def->label = L("Slice");
    def->tooltip = L("Slice the model and export the result.");
    def->cli = "slice|s";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("export_gcode", coBool);
    def->label = L("Export G-code");
    def->tooltip = L("Slice the model and export toolpaths as G-code.");
    def->cli = "export-gcode|gcode|g";
    def->set_default_value(new ConfigOptionBool(false));

    // Developer-facing; deliberately not translated.
    def = this->add("dump_config_defs", coBool);
    def->label = "Dump the print option definitions";
    def->tooltip = "Write every print option definition (type, default, enum values, limits, scope) as JSON to "
                   "stdout, for tools that read the option catalog.";
    def->cli = "dump-config-defs";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("check_settings_spec", coBool);
    def->label = "Check the settings row specification";
    def->tooltip = "Verify that every settable key has exactly one row in the settings specification or a "
                   "recorded reason to have none; prints each violation and exits with their count.";
    def->cli = "check-settings-spec";
    def->set_default_value(new ConfigOptionBool(false));

    // How an author checks a calibration file: the same reader the application uses, and its self-tests
    def = this->add("check_calibration", coString);
    def->label = L("Check calibration files");
    def->tooltip = L("Check a calibration file, or every calibration file in a folder, for its format, its limits "
                     "and the settings it may change. With --fixtures, also run each file's self-tests on the "
                     "fixtures they name. Prints one line per check, then the overall result.");
    def->cli = "check-calibration";
    def->set_default_value(new ConfigOptionString());

#if defined(PREFLIGHT_TEST_HOOKS)
    // A test hook for the harness, left out of the help and not translated
    def = this->add("import_orca_bundle", coString);
    def->label = "Import an OrcaSlicer bundle";
    def->tooltip = "Import the profiles of an OrcaSlicer bundle into the data folder given with --datadir, keeping "
                   "both profiles whenever a name is already taken, and print what was imported as JSON to stdout.";
    def->cli = "import-orca-bundle";
    def->set_default_value(new ConfigOptionString());
#endif
}

CLITransformConfigDef::CLITransformConfigDef()
{
    ConfigOptionDef *def;

    // Transform options:
    def = this->add("align_xy", coPoint);
    def->label = L("Align XY");
    def->tooltip = L("Align the model to the given point.");
    def->set_default_value(new ConfigOptionPoint(Vec2d(100, 100)));

    def = this->add("cut", coFloat);
    def->label = L("Cut");
    def->tooltip = L("Cut model at the given Z.");
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("center", coPoint);
    def->label = L("Center");
    def->tooltip = L("Center the print around the given center.");
    def->set_default_value(new ConfigOptionPoint(Vec2d(100, 100)));

    def = this->add("dont_arrange", coBool);
    def->label = L("Don't arrange");
    def->tooltip = L("Do not rearrange the given models before merging and keep their original XY coordinates.");

    def = this->add("ensure_on_bed", coBool);
    def->label = L("Ensure on build plate");
    def->tooltip = L(
        "Lift the object above the build plate when it is partially below. Enabled by default, use --no-ensure-on-bed to disable.");
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("duplicate", coInt);
    def->label = L("Duplicate");
    def->tooltip = L("Multiply copies by this factor.");
    def->min = 1;

    def = this->add("duplicate_grid", coPoint);
    def->label = L("Duplicate by grid");
    def->tooltip = L("Multiply copies by creating a grid.");

    def = this->add("merge", coBool);
    def->label = L("Merge");
    def->tooltip = L(
        "Arrange the supplied models in a plate and merge them in a single model in order to perform actions once.");
    def->cli = "merge|m";

    def = this->add("rotate", coFloat);
    def->label = L("Rotate");
    def->tooltip = L("Rotation angle around the Z axis in degrees.");
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("rotate_x", coFloat);
    def->label = L("Rotate around X");
    def->tooltip = L("Rotation angle around the X axis in degrees.");
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("rotate_y", coFloat);
    def->label = L("Rotate around Y");
    def->tooltip = L("Rotation angle around the Y axis in degrees.");
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("scale", coFloatOrPercent);
    def->label = L("Scale");
    def->tooltip = L("Scaling factor or percentage.");
    def->set_default_value(new ConfigOptionFloatOrPercent(1, false));

    def = this->add("split", coBool);
    def->label = L("Split");
    def->tooltip = L("Detect unconnected parts in the given model(s) and split them into separate objects.");

    def = this->add("scale_to_fit", coPoint3);
    def->label = L("Scale to Fit");
    def->tooltip = L("Scale to fit the given volume.");
    def->set_default_value(new ConfigOptionPoint3(Vec3d(0, 0, 0)));
}

CLIMiscConfigDef::CLIMiscConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("ignore_nonexistent_config", coBool);
    def->label = L("Ignore non-existent config files");
    def->tooltip = L("Do not fail if a file supplied to --load does not exist.");

    def = this->add("config_compatibility", coEnum);
    def->label = L(
        "Forward-compatibility rule when loading configurations from config files and project files (3MF, AMF).");
    def->tooltip = L(
        "This version of preFlight may not understand configurations produced by the newest preFlight versions. "
        "For example, newer preFlight may extend the list of supported firmware flavors. One may decide to "
        "bail out or to substitute an unknown value with a default silently or verbosely.");
    def->set_enum<ForwardCompatibilitySubstitutionRule>(
        std::initializer_list<std::pair<std::string_view, std::string_view>>{
            {"disable", L("Bail out on unknown configuration values")},
            {"enable", L("Enable reading unknown configuration values by verbosely substituting them with defaults.")},
            {"enable_silent",
             L("Enable reading unknown configuration values by silently substituting them with defaults.")}});
    def->set_default_value(
        new ConfigOptionEnum<ForwardCompatibilitySubstitutionRule>(ForwardCompatibilitySubstitutionRule::Enable));

    def = this->add("output", coString);
    def->label = L("Output File");
    def->tooltip = L(
        "The file where the output will be written (if not specified, it will be based on the input file).");
    def->cli = "output|o";

    def = this->add("datadir", coString);
    def->label = L("Data directory");
    def->tooltip = L(
        "Load and store settings at the given directory. This is useful for maintaining different profiles or including configurations from a network storage.");

    def = this->add("threads", coInt);
    def->label = L("Maximum number of threads");
    def->tooltip = L(
        "Sets the maximum number of threads the slicing process will use. If not defined, it will be decided automatically.");
    def->min = 1;

    def = this->add("loglevel", coInt);
    def->label = L("Logging level");
    def->tooltip = L("Sets logging sensitivity. 0:fatal, 1:error, 2:warning, 3:info, 4:debug, 5:trace\n"
                     "For example. loglevel=2 logs fatal, error and warning level messages.");
    def->min = 0;

    // Developer and automation switch; deliberately not translated. The GUI collects preprocessing consent
    // through its dialog; the console never reads that setting and runs scripts only on this explicit request.
    def = this->add("allow-scripts", coBool);
    def->label = "Allow preprocessing scripts";
    def->tooltip = "Run the Python preprocessing scripts enabled in the loaded profiles (print, filament, printer "
                   "order; relative script paths resolve against the resources directory, then the project "
                   "directory). Without this flag configured scripts are skipped with a warning.";
    def->cli = "allow-scripts";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("script-timeout", coFloat);
    def->label = "Preprocessing script timeout";
    def->tooltip = "Wall-clock limit in minutes for one preprocessing or export script call; a script past the "
                   "limit is interrupted and the slice fails with an error. 0 disables the limit. Default 5.";
    def->cli = "script-timeout";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(5.0));

    def = this->add("export-to-script", coBool);
    def->label = "Run the export script";
    def->tooltip = "After the G-code is written, hand its text to the export script of the print settings "
                   "(export_script_enabled, export_script), as Export to Script does in the application. Needs "
                   "--allow-scripts. The console still writes its own file; a script that fails fails the run.";
    def->cli = "export-to-script";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("debug", coString);
    def->label = L("Debug output categories");
    // Developer-facing diagnostic switch; deliberately not translated.
    def->tooltip = "Emit diagnostic output to stdout for the given comma-separated categories: "
                   "fill, perimeters, interlock, serpentine, baobab, support, stability, or all. Example: --debug "
                   "serpentine,fill";
    def->cli = "debug";
    def->set_default_value(new ConfigOptionString());

    // Developer-facing companions of --debug; deliberately not translated.
    def = this->add("debug-z", coString);
    def->label = "Debug output z window";
    def->tooltip = "Restrict --debug output to lines stamped inside this print z window: a single z "
                   "(--debug-z 27.3) or a range (--debug-z 27.1-27.4). Run-scoped lines (z 0) always pass.";
    def->cli = "debug-z";
    def->set_default_value(new ConfigOptionString());

    def = this->add("debug-geom", coBool);
    def->label = "Debug geometry sidecar";
    def->tooltip = "With a CLI export, write the pipeline geometry that the enabled --debug categories dump "
                   "as WKT records to <output>.geom.wkt (one G|z|category.tag|attrs|WKT record per line).";
    def->cli = "debug-geom";
    def->set_default_value(new ConfigOptionBool(false));

    // Developer-facing invalidation probe; deliberately not translated.
    def = this->add("reslice", coString);
    def->label = "Re-slice with a config delta";
    def->tooltip = "After the export, apply the key = value lines of this config file on top of the print "
                   "configuration, run the invalidation and a second process and export to <output>.re.gcode, "
                   "and print [RESLICE] lines naming the steps the change invalidated and the phase times. A "
                   "fresh slice with the same delta must be byte-identical to the re-sliced file.";
    def->cli = "reslice";
    def->set_default_value(new ConfigOptionString());

#ifdef PREFLIGHT_GUI
    def = this->add("opengl-aa", coBool);
    def->label = L("Automatic OpenGL antialiasing samples number selection");
    def->tooltip = L("Automatically select the highest number of samples for OpenGL antialiasing.");
    def->cli = "opengl-aa";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("opengl-version", coString);
    def->label = L("OpenGL version");
    def->tooltip = L("Select a specific version of OpenGL");
    def->cli = "opengl-version";
    def->set_default_value(new ConfigOptionString());

    def = this->add("opengl-compatibility", coBool);
    def->label = L("OpenGL compatibility profile");
    def->tooltip = L("Enable OpenGL compatibility profile");
    def->cli = "opengl-compatibility";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("opengl-debug", coBool);
    def->label = L("OpenGL debug output");
    def->tooltip = L("Activate OpenGL debug output on graphic cards which support it (OpenGL 4.3 or higher)");
    def->cli = "opengl-debug";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("single_instance", coBool);
    def->label = L("Single instance mode");
    def->tooltip = L("If enabled, the command line arguments are sent to an existing instance of GUI preFlight, "
                     "or an existing preFlight window is activated. "
                     "Overrides the \"single_instance\" configuration value from application preferences.");

    def = this->add("delete-after-load", coString);
    def->label = L("Delete files after loading");
    def->tooltip = L("Delete files after loading.");

#if (defined(_MSC_VER) || defined(__MINGW32__)) && defined(PREFLIGHT_GUI)
    def = this->add("sw_renderer", coBool);
    def->label = L("Render with a software renderer");
    def->tooltip = L(
        "Render with a software renderer. The bundled MESA software renderer is loaded instead of the default OpenGL driver.");
    def->min = 0;
#endif // _MSC_VER

    // for internal use only
    def = this->add("webdev", coBool);
    def->label = "Enable webdev tools"; // Not translated on purpose - for internal use only.
    def->tooltip = "Enable webdev tools";

    def = this->add("single_instance_on_url", coBool);
    def->label = "Single instance mode for preflight url"; // Not translated on purpose - for internal use only.
    def->tooltip = "Works as single_instance but only if preflight url is present.";

    // Passed by the restart after a crash: the restarted instance acts on the notice file and never
    // restarts again.
    def = this->add("show_crash_report", coString);
    def->label = "Show crash report"; // Not translated on purpose - for internal use only.
    def->tooltip = "The restart notice file written by a crashed preFlight. The restarted instance writes the "
                   "crashed process's dump, ends that process and shows the crash report.";

    // Passed by a crashed preFlight whose recovery would need its damaged heap: this instance only writes that
    // process's dump and ends it, without a window. One value, so no part of it is read as an input file.
    def = this->add("write_crash_dump", coString);
    def->label = "Write crash dump"; // Not translated on purpose - for internal use only.
    def->tooltip = "\"<pid> <start time> <thread> <exception pointers> <dump path>\" of a crashed preFlight. This "
                   "instance writes that process's dump, ends that process and exits without a window.";

#endif // PREFLIGHT_GUI
}

const CLIInputConfigDef cli_input_config_def;
const CLIActionsConfigDef cli_actions_config_def;
const CLITransformConfigDef cli_transform_config_def;
const CLIMiscConfigDef cli_misc_config_def;

// SlicingStatesConfigDefs

ReadOnlySlicingStatesConfigDef::ReadOnlySlicingStatesConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("zhop", coFloat);
    def->label = L("Current z-hop");
    def->tooltip = L("Contains z-hop present at the beginning of the custom G-code block.");
}

ReadWriteSlicingStatesConfigDef::ReadWriteSlicingStatesConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("position", coFloats);
    def->label = L("Position");
    def->tooltip = L(
        "Position of the extruder at the beginning of the custom G-code block. If the custom G-code travels somewhere else, "
        "it should write to this variable so preFlight knows where it travels from when it gets control back.");

    def = this->add("e_retracted", coFloats);
    def->label = L("Retraction");
    def->tooltip = L(
        "Retraction state at the beginning of the custom G-code block. If the custom G-code moves the extruder axis, "
        "it should write to this variable so preFlight deretracts correctly when it gets control back.");

    def = this->add("e_restart_extra", coFloats);
    def->label = L("Extra deretraction");
    def->tooltip = L("Currently planned extra extruder priming after deretraction.");

    def = this->add("e_position", coFloats);
    def->label = L("Absolute E position");
    def->tooltip = L("Current position of the extruder axis. Only used with absolute extruder addressing.");
}

OtherSlicingStatesConfigDef::OtherSlicingStatesConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("current_extruder", coInt);
    def->label = L("Current extruder");
    def->tooltip = L("Zero-based index of currently used extruder.");

    def = this->add("current_object_idx", coInt);
    def->label = L("Current object index");
    def->tooltip = L("Specific for sequential printing. Zero-based index of currently printed object.");

    def = this->add("has_single_extruder_multi_material_priming", coBool);
    def->label = L("Has single extruder MM priming");
    def->tooltip = L("Are the extra multi-material priming regions used in this print?");

    def = this->add("has_wipe_tower", coBool);
    def->label = L("Has wipe tower");
    def->tooltip = L("Whether or not wipe tower is being generated in the print.");

    def = this->add("initial_extruder", coInt);
    def->label = L("Initial extruder");
    def->tooltip = L("Zero-based index of the first extruder used in the print. Same as initial_tool.");

    def = this->add("initial_filament_type", coString);
    // TRN: Meaning 'filament type of the initial filament'
    def->label = L("Initial filament type");
    def->tooltip = L("String containing filament type of the first used extruder.");

    def = this->add("initial_tool", coInt);
    def->label = L("Initial tool");
    def->tooltip = L("Zero-based index of the first extruder used in the print. Same as initial_extruder.");

    def = this->add("is_extruder_used", coBools);
    def->label = L("Is extruder used?");
    def->tooltip = L("Vector of booleans stating whether a given extruder is used in the print.");
}

PrintStatisticsConfigDef::PrintStatisticsConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("extruded_volume", coFloats);
    def->label = L("Volume per extruder");
    def->tooltip = L("Total filament volume extruded per extruder during the entire print.");

    def = this->add("normal_print_time", coString);
    def->label = L("Print time (normal mode)");
    def->tooltip = L("Estimated print time when printed in normal mode (i.e. not in silent mode). Same as print_time.");

    def = this->add("num_printing_extruders", coInt);
    def->label = L("Number of printing extruders");
    def->tooltip = L("Number of extruders used during the print.");

    def = this->add("print_time", coString);
    def->label = L("Print time (normal mode)");
    def->tooltip = L(
        "Estimated print time when printed in normal mode (i.e. not in silent mode). Same as normal_print_time.");

    def = this->add("printing_filament_types", coString);
    def->label = L("Used filament types");
    def->tooltip = L("Comma-separated list of all filament types used during the print.");

    def = this->add("silent_print_time", coString);
    def->label = L("Print time (silent mode)");
    def->tooltip = L("Estimated print time when printed in silent mode.");

    def = this->add("total_cost", coFloat);
    def->label = L("Total cost");
    def->tooltip = L("Total cost of all material used in the print. Calculated from cost in Filament Settings.");

    def = this->add("total_weight", coFloat);
    def->label = L("Total weight");
    def->tooltip = L("Total weight of the print. Calculated from density in Filament Settings.");

    def = this->add("total_wipe_tower_cost", coFloat);
    def->label = L("Total wipe tower cost");
    def->tooltip = L("Total cost of the material wasted on the wipe tower. Calculated from cost in Filament Settings.");

    def = this->add("total_wipe_tower_filament", coFloat);
    def->label = L("Wipe tower volume");
    def->tooltip = L("Total filament volume extruded on the wipe tower.");

    def = this->add("used_filament", coFloat);
    def->label = L("Used filament");
    def->tooltip = L("Total length of filament used in the print.");

    def = this->add("total_toolchanges", coInt);
    def->label = L("Total number of toolchanges");
    def->tooltip = L("Number of toolchanges during the print.");

    def = this->add("extruded_volume_total", coFloat);
    def->label = L("Total volume");
    def->tooltip = L("Total volume of filament used during the entire print.");

    def = this->add("extruded_weight", coFloats);
    def->label = L("Weight per extruder");
    def->tooltip = L(
        "Weight per extruder extruded during the entire print. Calculated from density in Filament Settings.");

    def = this->add("extruded_weight_total", coFloat);
    def->label = L("Total weight");
    def->tooltip = L("Total weight of the print. Calculated from density in Filament Settings.");

    def = this->add("total_layer_count", coInt);
    def->label = L("Total layer count");
    def->tooltip = L("Number of layers in the entire print.");
}

ObjectsInfoConfigDef::ObjectsInfoConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("num_objects", coInt);
    def->label = L("Number of objects");
    def->tooltip = L("Total number of objects in the print.");

    def = this->add("num_instances", coInt);
    def->label = L("Number of instances");
    def->tooltip = L("Total number of object instances in the print, summed over all objects.");

    def = this->add("scale", coStrings);
    def->label = L("Scale per object");
    def->tooltip = L("Contains a string with the information about what scaling was applied to the individual objects. "
                     "Indexing of the objects is zero-based (first object has index 0).\n"
                     "Example: 'x:100% y:50% z:100%'.");

    def = this->add("input_filename_base", coString);
    def->label = L("Input filename without extension");
    def->tooltip = L("Source filename of the first object, without extension.");
}

DimensionsConfigDef::DimensionsConfigDef()
{
    ConfigOptionDef *def;

    const std::string point_tooltip = L("The vector has two elements: x and y coordinate of the point. Values in mm.");
    const std::string bb_size_tooltip = L(
        "The vector has two elements: x and y dimension of the bounding box. Values in mm.");

    def = this->add("first_layer_print_convex_hull", coPoints);
    def->label = L("First layer convex hull");
    def->tooltip = L("Vector of points of the first layer convex hull. Each element has the following format: "
                     "'[x, y]' (x and y are floating-point numbers in mm).");

    def = this->add("first_layer_print_min", coFloats);
    def->label = L("Bottom-left corner of first layer bounding box");
    def->tooltip = point_tooltip;

    def = this->add("first_layer_print_max", coFloats);
    def->label = L("Top-right corner of first layer bounding box");
    def->tooltip = point_tooltip;

    def = this->add("first_layer_print_size", coFloats);
    def->label = L("Size of the first layer bounding box");
    def->tooltip = bb_size_tooltip;

    def = this->add("print_bed_min", coFloats);
    def->label = L("Bottom-left corner of the build plate bounding box");
    def->tooltip = point_tooltip;

    def = this->add("print_bed_max", coFloats);
    def->label = L("Top-right corner of the build plate bounding box");
    def->tooltip = point_tooltip;

    def = this->add("print_bed_size", coFloats);
    def->label = L("Size of the build plate bounding box");
    def->tooltip = bb_size_tooltip;
}

TimestampsConfigDef::TimestampsConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("timestamp", coString);
    def->label = L("Timestamp");
    def->tooltip = L("String containing current time in yyyyMMdd-hhmmss format.");

    def = this->add("year", coInt);
    def->label = L("Year");

    def = this->add("month", coInt);
    def->label = L("Month");

    def = this->add("day", coInt);
    def->label = L("Day");

    def = this->add("hour", coInt);
    def->label = L("Hour");

    def = this->add("minute", coInt);
    def->label = L("Minute");

    def = this->add("second", coInt);
    def->label = L("Second");
}

OtherPresetsConfigDef::OtherPresetsConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("num_extruders", coInt);
    def->label = L("Number of extruders");
    def->tooltip = L("Total number of extruders, regardless of whether they are used in the current print.");

    def = this->add("print_preset", coString);
    def->label = L("Print preset name");
    def->tooltip = L("Name of the print preset used for slicing.");

    def = this->add("filament_preset", coStrings);
    def->label = L("Filament preset name");
    def->tooltip = L("Names of the filament presets used for slicing. The variable is a vector "
                     "containing one name for each extruder.");

    def = this->add("printer_preset", coString);
    def->label = L("Printer preset name");
    def->tooltip = L("Name of the printer preset used for slicing.");

    def = this->add("physical_printer_preset", coString);
    def->label = L("Physical printer name");
    def->tooltip = L("Name of the physical printer used for slicing.");
}

static std::map<t_custom_gcode_key, t_config_option_keys> s_CustomGcodeSpecificPlaceholders{
    {"start_filament_gcode", {"layer_num", "layer_z", "max_layer_z", "filament_extruder_id"}},
    {"end_filament_gcode", {"layer_num", "layer_z", "max_layer_z", "filament_extruder_id"}},
    {"end_gcode", {"layer_num", "layer_z", "max_layer_z", "filament_extruder_id"}},
    {"before_layer_gcode", {"layer_num", "layer_z", "max_layer_z"}},
    {"layer_gcode", {"layer_num", "layer_z", "max_layer_z"}},
    {"toolchange_gcode", {"layer_num", "layer_z", "max_layer_z", "previous_extruder", "next_extruder", "toolchange_z"}},
    {"color_change_gcode", {"color_change_extruder"}},
    {"pause_print_gcode", {"color_change_extruder"}},
};

const std::map<t_custom_gcode_key, t_config_option_keys> &custom_gcode_specific_placeholders()
{
    return s_CustomGcodeSpecificPlaceholders;
}

CustomGcodeSpecificConfigDef::CustomGcodeSpecificConfigDef()
{
    ConfigOptionDef *def;

    def = this->add("layer_num", coInt);
    def->label = L("Layer number");
    def->tooltip = L("Zero-based index of the current layer (i.e. first layer is number 0).");

    def = this->add("layer_z", coFloat);
    def->label = L("Layer Z");
    def->tooltip = L("Height of the current layer above the build plate, measured to the top of the layer.");

    def = this->add("max_layer_z", coFloat);
    def->label = L("Maximal layer Z");
    def->tooltip = L("Height of the last layer above the build plate.");

    def = this->add("filament_extruder_id", coInt);
    def->label = L("Current extruder index");
    def->tooltip = L("Zero-based index of currently used extruder (i.e. first extruder has index 0).");

    def = this->add("previous_extruder", coInt);
    def->label = L("Previous extruder");
    def->tooltip = L(
        "Index of the extruder that is being unloaded. The index is zero based (first extruder has index 0).");

    def = this->add("next_extruder", coInt);
    def->label = L("Next extruder");
    def->tooltip = L(
        "Index of the extruder that is being loaded. The index is zero based (first extruder has index 0).");

    def = this->add("toolchange_z", coFloat);
    def->label = L("Toolchange Z");
    def->tooltip = L(
        "Height above the build plate when the toolchange takes place. Usually the same as layer_z, but can be different.");

    def = this->add("color_change_extruder", coInt);
    // TRN: This is a label in custom g-code editor dialog, belonging to color_change_extruder. Denoted index of the extruder for which color change is performed.
    def->label = L("Color change extruder");
    def->tooltip = L(
        "Index of the extruder for which color change will be performed. The index is zero based (first extruder has index 0).");
}

const CustomGcodeSpecificConfigDef custom_gcode_specific_config_def;

uint64_t ModelConfig::s_last_timestamp = 1;

static Points to_points(const std::vector<Vec2d> &dpts)
{
    Points pts;
    pts.reserve(dpts.size());
    for (auto &v : dpts)
        pts.emplace_back(coord_t(scale_(v.x())), coord_t(scale_(v.y())));
    return pts;
}

Points get_bed_shape(const DynamicPrintConfig &config)
{
    const auto *bed_shape_opt = config.opt<ConfigOptionPoints>("bed_shape");
    if (!bed_shape_opt)
    {
        // Here, it is certain that the bed shape is missing, so an infinite one
        // has to be used, but still, the center of bed can be queried
        if (auto center_opt = config.opt<ConfigOptionPoint>("center"))
            return {scaled(center_opt->value)};

        return {};
    }

    return to_points(bed_shape_opt->values);
}

Points get_bed_shape(const PrintConfig &cfg)
{
    return to_points(cfg.bed_shape.values);
}

// The keywords an XL profile carries in its printer notes
static bool is_XL_printer(const std::string &printer_notes)
{
    return boost::algorithm::contains(printer_notes, "PRINTER_VENDOR_PRUSA3D") &&
           boost::algorithm::contains(printer_notes, "PRINTER_MODEL_XL");
}

bool is_XL_printer(const DynamicPrintConfig &cfg)
{
    auto *printer_notes = cfg.opt<ConfigOptionString>("printer_notes");
    return printer_notes && is_XL_printer(printer_notes->value);
}

bool is_XL_printer(const PrintConfig &cfg)
{
    return is_XL_printer(cfg.printer_notes.value);
}

} // namespace Luminary

#include <cereal/types/polymorphic.hpp> // IWYU pragma: keep

CEREAL_REGISTER_TYPE(Luminary::DynamicPrintConfig)
CEREAL_REGISTER_POLYMORPHIC_RELATION(Luminary::DynamicConfig, Luminary::DynamicPrintConfig)
