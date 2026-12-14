///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Lukáš Matěna @lukasmatena, Vojtěch Bubník @bubnikv, Enrico Turri @enricoturri1966, Pavel Mikuš @Godrak, Oleksandra Iushchenko @YuSanka, Lukáš Hejl @hejllukas, Filip Sykala @Jony01, David Kocík @kocikdav
///|/ Copyright (c) SuperSlicer 2023 Remi Durand @supermerill
///|/ Copyright (c) 2021 Justin Schuh @jschuh
///|/ Copyright (c) 2020 Paul Arden @ardenpm
///|/ Copyright (c) 2020 sckunkle
///|/ Copyright (c) 2020 Kyle Maas @KyleMaas
///|/ Copyright (c) 2019 Thomas Moore
///|/ Copyright (c) 2019 Bryan Smith
///|/ Copyright (c) Slic3r 2015 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2016 Chow Loong Jin @hyperair
///|/ Copyright (c) 2015 Maksim Derbasov @ntfshard
///|/ Copyright (c) 2015 Vicious-one @Vicious-one
///|/ Copyright (c) 2015 Luís Andrade
///|/
///|/ Copyright (c) Slic3r 2011 - 2015 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2013 Robert Giseburt
///|/ Copyright (c) 2012 Mark Hindess
///|/ Copyright (c) 2012 Henrik Brix Andersen @henrikbrixandersen
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "luminary/config/model/Config.hpp"
#include "luminary/core/diagnostics/PerfTiming.hpp"
#include "luminary/geometry/transform/Geometry.hpp"
#include "luminary/geometry/circle/Circle.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/analysis/extrusion_annotation/ExtrusionProcessor.hpp"
#include "luminary/core/I18N.hpp"
#include "GCode.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/gcode/interpret/GCodeObject.hpp"
// The realised-value check of a calibration test, the refusal it throws, and the test's two comment lines.
#include "luminary/calibration/Calibration.hpp"
#include "luminary/calibration/CalibrationCodes.hpp"
#include "luminary/calibration/CalibrationRuns.hpp"
#include "luminary/calibration/CalibrationSeamLine.hpp"

#ifdef _WIN32
#include <malloc.h> // For _heapmin()
#endif
#include "luminary/core/Exception.hpp"
#include "luminary/toolpath/extrusion/ExtrusionEntity.hpp"
#include "luminary/geometry/hull/ConvexHull.hpp"
#include "LabelObjects.hpp"
#include "OverhangRoles.hpp"
#include "PrintExtents.hpp"
#include "SeamGap.hpp"
#include "SpeedLimits.hpp"
#include "luminary/config/thumbnails/Thumbnails.hpp"
#include "luminary/layer/wipe_tower/WipeTower.hpp"
#include "luminary/gcode/wipe_tower/WipeTowerIntegration.hpp"
#include "luminary/gcode/emit/travel/Travels.hpp"
#include "luminary/toolpath/diagnostics/DebugFingerprint.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "luminary/geometry/contours/Polygon.hpp"

#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/config/catalog/MachineLimits.hpp"
#include "luminary/toolpath/ordering/ShortestPath.hpp"
#include "luminary/toolpath/travel/TravelOptimization.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/platform/concurrency/Thread.hpp"
#include "luminary/core/text/Duration.hpp"
#include "luminary/platform/process/Memory.hpp"
#include "luminary/platform/process/Process.hpp"
#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/core/Prelude.hpp"
#include "LocalesUtils.hpp"
#include "luminary/core/format.hpp"
#include "luminary/platform/time/Time.hpp"

#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <exception> // std::exception, which the precompiled header had been supplying
#include <list>      // std::list, which the precompiled header had been supplying
#include <math.h>
#include <optional>
#include <string>
#include <string_view>

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/find.hpp>
#include <boost/foreach.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include <boost/nowide/iostream.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/cstdlib.hpp>

#include "luminary/geometry/diagnostics/SVG.hpp"

#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>

// Intel redesigned some TBB interface considerably when merging TBB with their oneAPI set of libraries.
// We are using quite an old TBB 2017 U7. Before we update our build servers, let's use the old API, which is deprecated in up to date TBB.
#if !defined(TBB_VERSION_MAJOR)
#include <tbb/version.h>
#endif
#if !defined(TBB_VERSION_MAJOR)
static_assert(false, "TBB_VERSION_MAJOR not defined");
#endif
#if TBB_VERSION_MAJOR >= 2021
#include <tbb/parallel_pipeline.h>
using tbb_filtermode = tbb::filter_mode;
#else
#include <tbb/pipeline.h>
using tbb_filtermode = tbb::filter;
#endif

using namespace std::literals::string_view_literals;

#include <assert.h>

namespace Luminary
{

// Only add a newline in case the current G-code does not end with a newline.
static inline void check_add_eol(std::string &gcode)
{
    if (!gcode.empty() && gcode.back() != '\n')
        gcode += '\n';
}

// Return true if tch_prefix is found in custom_gcode
static bool custom_gcode_changes_tool(const std::string &custom_gcode, const std::string &tch_prefix,
                                      unsigned next_extruder)
{
    bool ok = false;
    size_t from_pos = 0;
    size_t pos = 0;
    while ((pos = custom_gcode.find(tch_prefix, from_pos)) != std::string::npos)
    {
        if (pos + 1 == custom_gcode.size())
            break;
        from_pos = pos + 1;
        // only whitespace is allowed before the command
        while (--pos < custom_gcode.size() && custom_gcode[pos] != '\n')
        {
            if (!std::isspace(custom_gcode[pos]))
                goto NEXT;
        }
        {
            // we should also check that the extruder changes to what was expected
            std::istringstream ss(custom_gcode.substr(from_pos, std::string::npos));
            unsigned num = 0;
            if (ss >> num)
                ok = (num == next_extruder);
        }
    NEXT:;
    }
    return ok;
}

bool ooze_prevention_cools_tool(const ConfigOptionIntsNullable &idle_temperature, const int standby_temperature_delta,
                                const unsigned int tool)
{
    return !idle_temperature.is_nil(tool) || standby_temperature_delta != 0;
}

std::vector<unsigned int> sequential_ordering_extruders(
    const std::vector<const void *> &objects, const std::function<ToolOrderingSummary(size_t, unsigned int)> &build)
{
    std::vector<unsigned int> result;
    unsigned int previous = static_cast<unsigned int>(-1);
    bool have = false;
    const void *built_object = nullptr;
    unsigned int built_with = static_cast<unsigned int>(-1);
    ToolOrderingSummary summary;
    for (size_t i = 0; i < objects.size(); ++i)
    {
        // The same object built after the same tool has the same ordering.
        if (!(have && objects[i] == built_object && previous == built_with))
        {
            summary = build(i, previous);
            built_object = objects[i];
            built_with = previous;
            have = true;
        }
        // An ordering that prints nothing leaves the tool the next one is built after unchanged.
        if (summary.first == static_cast<unsigned int>(-1))
            continue;
        result.insert(result.end(), summary.all.begin(), summary.all.end());
        previous = summary.last;
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::vector<unsigned int> sequential_writer_extruders(std::vector<unsigned int> named,
                                                      const std::vector<unsigned int> &ordering,
                                                      std::vector<unsigned int> *added)
{
    std::sort(named.begin(), named.end());
    named.erase(std::unique(named.begin(), named.end()), named.end());
    std::vector<unsigned int> extra;
    for (const unsigned int tool : ordering)
        if (!std::binary_search(named.begin(), named.end(), tool))
            extra.push_back(tool);
    std::sort(extra.begin(), extra.end());
    extra.erase(std::unique(extra.begin(), extra.end()), extra.end());
    std::vector<unsigned int> result = named;
    result.insert(result.end(), extra.begin(), extra.end());
    std::sort(result.begin(), result.end());
    if (added != nullptr)
        *added = std::move(extra);
    return result;
}

unsigned int first_extruder_not_in(const std::vector<unsigned int> &list, const std::vector<unsigned int> &tools)
{
    for (const unsigned int tool : tools)
        if (!std::binary_search(list.begin(), list.end(), tool))
            return tool;
    return static_cast<unsigned int>(-1);
}

PrintAccelerationGap print_acceleration_gap(const Print &print)
{
    bool at_zero = !(print.default_object_config().default_acceleration.value > 0);
    bool above_zero = !at_zero;
    // Each object's config holds its own value where it has one, else the project's
    for (const PrintObject *object : print.objects())
    {
        if (object->config().default_acceleration.value > 0)
            above_zero = true;
        else
            at_zero = true;
    }
    if (!at_zero)
        return PrintAccelerationGap::None;
    return above_zero ? PrintAccelerationGap::Part : PrintAccelerationGap::Whole;
}

PrintAccelerationGap refused_travel_acceleration(const Print &print)
{
    const PrintConfig &config = print.config();
    if (GCodeWriter::supports_separate_travel_acceleration(config.gcode_flavor.value))
        return PrintAccelerationGap::None;
    if (!(config.travel_acceleration.value > 0) && !(config.travel_short_distance_acceleration.value > 0))
        return PrintAccelerationGap::None;
    return print_acceleration_gap(print);
}

// A sequential print selects the tools of its orderings, so each of them needs its own entry in the writer: a
// tool without one would be printed from another tool's entry or read past the writer's list.
static void throw_if_ordering_tool_not_in_writer(const GCodeWriter &writer, const ToolOrdering &ordering)
{
    std::vector<unsigned int> ids;
    ids.reserve(writer.extruders().size());
    for (const Extruder &extruder : writer.extruders())
        ids.push_back(extruder.id());
    if (first_extruder_not_in(ids, ordering.all_extruders()) != static_cast<unsigned int>(-1))
    {
        DBG_COUNT("SEQUENTIAL_ORDERING_TOOL_NOT_IN_WRITER");
        throw Luminary::RuntimeError(
            Luminary::format(_u8L("Internal error: %1%"), "SEQUENTIAL_ORDERING_TOOL_NOT_IN_WRITER"));
    }
}

std::string OozePrevention::pre_toolchange(GCodeGenerator &gcodegen)
{
    std::string gcode;

    unsigned int extruder_id = gcodegen.writer().extruder()->id();
    const ConfigOptionIntsNullable &filament_idle_temp = gcodegen.config().idle_temperature;
    const int standby_delta = gcodegen.config().standby_temperature_delta.value;
    if (!ooze_prevention_cools_tool(filament_idle_temp, standby_delta, extruder_id))
        return gcode;
    // A print temperature of 0 leaves the temperature to the user, and the reheat skips such a tool, so it is
    // not cooled either.
    const int print_temp = this->_get_temp(gcodegen);
    if (print_temp <= 0)
    {
        DBG_COUNT("OOZE_COOLDOWN_SKIPPED_NO_TEMPERATURE");
        return gcode;
    }
    if (filament_idle_temp.is_nil(extruder_id))
    {
        // There is no idle temperature defined in filament settings.
        // Use the delta value from print config.
        const int standby_temp = print_temp + standby_delta;
        // A delta that reaches 0 or below gives no temperature to write.
        if (standby_temp <= 0)
        {
            DBG_COUNT("OOZE_COOLDOWN_SKIPPED_NO_TEMPERATURE");
            return gcode;
        }
        // we assume that heating is always slower than cooling, so no need to block
        gcode += gcodegen.writer().set_temperature(standby_temp, false, extruder_id);
        gcode.pop_back();
        gcode += " ;cooldown\n"; // this is a marker for GCodeProcessor, so it can supress the commands when needed
    }
    else
    {
        // Use the value from filament settings. That one is absolute, not delta.
        gcode += gcodegen.writer().set_temperature(filament_idle_temp.get_at(extruder_id), false, extruder_id);
        gcode.pop_back();
        gcode += " ;cooldown\n"; // this is a marker for GCodeProcessor, so it can supress the commands when needed
    }

    return gcode;
}

std::string OozePrevention::post_toolchange(GCodeGenerator &gcodegen)
{
    const unsigned int id = gcodegen.writer().extruder()->id();
    const int standby_delta = gcodegen.config().standby_temperature_delta.value;
    // Only a tool that ooze prevention cooled is heated again.
    if (!ooze_prevention_cools_tool(gcodegen.config().idle_temperature, standby_delta, id))
        return std::string();
    const int temp = this->_get_temp(gcodegen);
    // A print temperature of 0 leaves the temperature to the user; S0 would switch the heater off.
    if (temp <= 0)
    {
        DBG_COUNT("OOZE_REHEAT_SKIPPED_NO_TEMPERATURE");
        return std::string();
    }
    std::string gcode;
    const GCodeFlavor flavor = gcodegen.config().gcode_flavor.value;
    if (flavor == gcfMakerWare || flavor == gcfSailfish)
    {
        // These flavours have no command that waits for a temperature, so the reheat is set without a wait.
        gcode = gcodegen.writer().set_temperature(temp, false, id);
        DBG_COUNT("OOZE_REHEAT_WITHOUT_WAIT_COMMAND");
    }
    else
        gcode = gcodegen.writer().set_temperature(temp, true, id);
    // With the delta at 0 the tool was cooled to its idle temperature.
    if (!gcode.empty() && standby_delta == 0)
        DBG_COUNT("OOZE_REHEAT_FOR_IDLE_TEMPERATURE");
    return gcode;
}

int OozePrevention::_get_temp(const GCodeGenerator &gcodegen) const
{
    // First layer temperature should be used when on the first layer (obviously) and when
    // "other layers" is set to zero (which means it should not be used).
    return (gcodegen.layer() == nullptr || gcodegen.layer()->id() == 0 ||
            gcodegen.config().temperature.get_at(gcodegen.writer().extruder()->id()) == 0)
               ? gcodegen.config().first_layer_temperature.get_at(gcodegen.writer().extruder()->id())
               : gcodegen.config().temperature.get_at(gcodegen.writer().extruder()->id());
}

#define EXTRUDER_CONFIG(OPT) m_config.OPT.get_at(m_writer.extruder()->id())

void GCodeGenerator::PlaceholderParserIntegration::reset()
{
    this->failed_templates.clear();
    this->output_config.clear();
    this->opt_position = nullptr;
    this->opt_zhop = nullptr;
    this->opt_e_position = nullptr;
    this->opt_e_retracted = nullptr;
    this->opt_e_restart_extra = nullptr;
    this->opt_extruded_volume = nullptr;
    this->opt_extruded_weight = nullptr;
    this->opt_extruded_volume_total = nullptr;
    this->opt_extruded_weight_total = nullptr;
    this->num_extruders = 0;
    this->position.clear();
    this->e_position.clear();
    this->e_retracted.clear();
    this->e_restart_extra.clear();
}

void GCodeGenerator::PlaceholderParserIntegration::init(const GCodeWriter &writer)
{
    this->reset();
    const std::vector<Extruder> &extruders = writer.extruders();
    if (!extruders.empty())
    {
        this->num_extruders = extruders.back().id() + 1;
        this->e_retracted.assign(num_extruders, 0);
        this->e_restart_extra.assign(num_extruders, 0);
        this->opt_e_retracted = new ConfigOptionFloats(e_retracted);
        this->opt_e_restart_extra = new ConfigOptionFloats(e_restart_extra);
        this->output_config.set_key_value("e_retracted", this->opt_e_retracted);
        this->output_config.set_key_value("e_restart_extra", this->opt_e_restart_extra);
        if (!writer.config.use_relative_e_distances)
        {
            e_position.assign(num_extruders, 0);
            opt_e_position = new ConfigOptionFloats(e_position);
            this->output_config.set_key_value("e_position", opt_e_position);
        }
    }
    this->opt_extruded_volume = new ConfigOptionFloats(this->num_extruders, 0.f);
    this->opt_extruded_weight = new ConfigOptionFloats(this->num_extruders, 0.f);
    this->opt_extruded_volume_total = new ConfigOptionFloat(0.f);
    this->opt_extruded_weight_total = new ConfigOptionFloat(0.f);
    this->parser.set("extruded_volume", this->opt_extruded_volume);
    this->parser.set("extruded_weight", this->opt_extruded_weight);
    this->parser.set("extruded_volume_total", this->opt_extruded_volume_total);
    this->parser.set("extruded_weight_total", this->opt_extruded_weight_total);

    // Reserve buffer for current position.
    this->position.assign(3, 0);
    this->opt_position = new ConfigOptionFloats(this->position);
    this->output_config.set_key_value("position", this->opt_position);

    // Store zhop variable into the parser itself, it is a read-only variable to the script.
    this->opt_zhop = new ConfigOptionFloat(writer.get_zhop());
    this->parser.set("zhop", this->opt_zhop);
}

void GCodeGenerator::PlaceholderParserIntegration::update_from_gcodewriter(const GCodeWriter &writer,
                                                                           const WipeTowerData &wipe_tower_data)
{
    memcpy(this->position.data(), writer.get_position().data(), sizeof(double) * 3);
    this->opt_position->values = this->position;

    if (this->num_extruders > 0)
    {
        const std::vector<Extruder> &extruders = writer.extruders();
        assert(!extruders.empty() && num_extruders == extruders.back().id() + 1);
        this->e_retracted.assign(num_extruders, 0);
        this->e_restart_extra.assign(num_extruders, 0);
        this->opt_extruded_volume->values.assign(num_extruders, 0);
        this->opt_extruded_weight->values.assign(num_extruders, 0);
        double total_volume = 0.;
        double total_weight = 0.;
        for (const Extruder &e : extruders)
        {
            this->e_retracted[e.id()] = e.retracted();
            this->e_restart_extra[e.id()] = e.restart_extra();

            // Wipe tower filament consumption has to be added separately, because that gcode is not generated by GCodeWriter.
            double wt_vol = 0.;
            const std::vector<std::pair<float, std::vector<float>>> &wtuf = wipe_tower_data.used_filament_until_layer;
            if (!wtuf.empty())
            {
                auto it = std::lower_bound(wtuf.begin(), wtuf.end(), writer.get_position().z(),
                                           [](const auto &a, const float &val) { return a.first < val; });
                if (it == wtuf.end())
                    it = wtuf.end() - 1;
                wt_vol = it->second[e.id()] * e.filament_crossection();
            }

            double v = e.extruded_volume() + wt_vol;
            double w = v * e.filament_density() * 0.001;
            this->opt_extruded_volume->values[e.id()] = v;
            this->opt_extruded_weight->values[e.id()] = w;
            total_volume += v;
            total_weight += w;
        }
        opt_extruded_volume_total->value = total_volume;
        opt_extruded_weight_total->value = total_weight;
        opt_e_retracted->values = this->e_retracted;
        opt_e_restart_extra->values = this->e_restart_extra;
        if (!writer.config.use_relative_e_distances)
        {
            this->e_position.assign(num_extruders, 0);
            for (const Extruder &e : extruders)
                this->e_position[e.id()] = e.position();
            this->opt_e_position->values = this->e_position;
        }
    }
}

// Throw if any of the output vector variables were resized by the script.
void GCodeGenerator::PlaceholderParserIntegration::validate_output_vector_variables()
{
    if (this->opt_position->values.size() != 3)
        throw Luminary::RuntimeError("\"position\" output variable must not be resized by the script.");
    if (this->num_extruders > 0)
    {
        if (this->opt_e_position && this->opt_e_position->values.size() != this->num_extruders)
            throw Luminary::RuntimeError("\"e_position\" output variable must not be resized by the script.");
        if (this->opt_e_retracted->values.size() != this->num_extruders)
            throw Luminary::RuntimeError("\"e_retracted\" output variable must not be resized by the script.");
        if (this->opt_e_restart_extra->values.size() != this->num_extruders)
            throw Luminary::RuntimeError("\"e_restart_extra\" output variable must not be resized by the script.");
    }
}

// Collect pairs of object_layer + support_layer sorted by print_z.
// object_layer & support_layer are considered to be on the same print_z, if they are not further than EPSILON.
GCodeGenerator::ObjectsLayerToPrint GCodeGenerator::collect_layers_to_print(const PrintObject &object)
{
    GCodeGenerator::ObjectsLayerToPrint layers_to_print;
    layers_to_print.reserve(object.layers().size() + object.support_layers().size());

    std::vector<std::pair<double, double>> warning_ranges;

    // Pair the object layers with the support layers by z.
    size_t idx_object_layer = 0;
    size_t idx_support_layer = 0;
    const ObjectLayerToPrint *last_extrusion_layer = nullptr;
    while (idx_object_layer < object.layers().size() || idx_support_layer < object.support_layers().size())
    {
        ObjectLayerToPrint layer_to_print;
        layer_to_print.object_layer = (idx_object_layer < object.layers().size()) ? object.layers()[idx_object_layer++]
                                                                                  : nullptr;
        layer_to_print.support_layer = (idx_support_layer < object.support_layers().size())
                                           ? object.support_layers()[idx_support_layer++]
                                           : nullptr;
        if (layer_to_print.object_layer && layer_to_print.support_layer)
        {
            if (layer_to_print.object_layer->print_z < layer_to_print.support_layer->print_z - EPSILON)
            {
                layer_to_print.support_layer = nullptr;
                --idx_support_layer;
            }
            else if (layer_to_print.support_layer->print_z < layer_to_print.object_layer->print_z - EPSILON)
            {
                layer_to_print.object_layer = nullptr;
                --idx_object_layer;
            }
        }

        layers_to_print.emplace_back(layer_to_print);

        bool has_extrusions = (layer_to_print.object_layer && layer_to_print.object_layer->has_extrusions()) ||
                              (layer_to_print.support_layer && layer_to_print.support_layer->has_extrusions());

        // Check that there are extrusions on the very first layer. The case with empty
        // first layer may result in skirt/brim in the air and maybe other issues.
        if (layers_to_print.size() == 1u)
        {
            if (!has_extrusions)
                throw Luminary::SlicingError(_u8L("There is an object with no extrusions in the first layer.") + "\n" +
                                             _u8L("Object name") + ": " + object.model_object()->name);
        }

        // In case there are extrusions on this layer, check there is a layer to lay it on.
        if ((layer_to_print.object_layer && layer_to_print.object_layer->has_extrusions())
            // Allow empty support layers, as the support generator may produce no extrusions for non-empty support regions.
            || (layer_to_print.support_layer /* && layer_to_print.support_layer->has_extrusions() */))
        {
            bool has_interface_layers = object.config().support_material_interface_layers > 0;
            double top_cd;
            switch (object.config().support_material_contact_distance.value)
            {
            case stcgNoGap:
                top_cd = 0.0;
                break;
            case stcgHalfLayer:
                top_cd = has_interface_layers ? object.config().layer_height * 0.5 : object.config().layer_height;
                break;
            case stcgFullLayer:
                top_cd = object.config().layer_height;
                break;
            case stcgCustom:
                if (has_interface_layers)
                {
                    top_cd = std::max(0.0, object.config().support_material_contact_distance_custom.value);
                }
                else
                {
                    top_cd = (object.config().support_material_contact_distance_custom.value > 0)
                                 ? object.config().layer_height
                                 : 0.0;
                }
                break;
            default:
                top_cd = 0.0;
                break;
            }
            double bottom_cd;
            switch (object.config().support_material_bottom_contact_distance.value)
            {
            case sbcgHalfLayer:
                bottom_cd = object.config().layer_height * 0.5;
                break;
            case sbcgFullLayer:
                bottom_cd = object.config().layer_height;
                break;
            case sbcgNoGap:
            default:
                bottom_cd = 0;
                break;
            }

            double extra_gap = (layer_to_print.support_layer ? bottom_cd : top_cd);

            double maximal_print_z = (last_extrusion_layer ? last_extrusion_layer->print_z() : 0.) +
                                     layer_to_print.layer()->height + std::max(0., extra_gap);
            // Negative support_contact_z is not taken into account, it can result in false positives in cases
            // where previous layer has object extrusions too

            if (has_extrusions && layer_to_print.print_z() > maximal_print_z + 2. * EPSILON)
                warning_ranges.emplace_back(
                    std::make_pair((last_extrusion_layer ? last_extrusion_layer->print_z() : 0.),
                                   layers_to_print.back().print_z()));
        }
        // Remember last layer with extrusions.
        if (has_extrusions)
            last_extrusion_layer = &layers_to_print.back();
    }

    if (!warning_ranges.empty())
    {
        std::string warning;
        size_t i = 0;
        for (i = 0; i < std::min(warning_ranges.size(), size_t(3)); ++i)
            warning += Luminary::format(_u8L("Empty layer between %1% and %2%."), warning_ranges[i].first,
                                        warning_ranges[i].second) +
                       "\n";
        if (i < warning_ranges.size())
            warning += _u8L("(Some lines not shown)") + "\n";
        warning += "\n";
        warning +=
            Luminary::format(_u8L("Object name: %1%"), object.model_object()->name) + "\n\n" +
            _u8L(
                "Make sure the object is printable. This is usually caused by negligibly small extrusions or by a faulty model. "
                "Try to repair the model or change its orientation on the build plate.");

        const_cast<Print *>(object.print())->active_step_add_warning(PrintStateBase::WarningLevel::CRITICAL, warning);
    }

    return layers_to_print;
}

// Prepare for non-sequential printing of multiple objects: Support resp. object layers with nearly identical print_z
// will be printed for  all objects at once.
// Return a list of <print_z, per object ObjectLayerToPrint> items.
std::vector<std::pair<coordf_t, GCodeGenerator::ObjectsLayerToPrint>> GCodeGenerator::collect_layers_to_print(
    const Print &print)
{
    struct OrderingItem
    {
        coordf_t print_z;
        size_t object_idx;
        size_t layer_idx;
    };

    std::vector<ObjectsLayerToPrint> per_object(print.objects().size(), ObjectsLayerToPrint());
    std::vector<OrderingItem> ordering;
    for (size_t i = 0; i < print.objects().size(); ++i)
    {
        per_object[i] = collect_layers_to_print(*print.objects()[i]);
        OrderingItem ordering_item;
        ordering_item.object_idx = i;
        ordering.reserve(ordering.size() + per_object[i].size());
        const ObjectLayerToPrint &front = per_object[i].front();
        for (const ObjectLayerToPrint &ltp : per_object[i])
        {
            ordering_item.print_z = ltp.print_z();
            ordering_item.layer_idx = &ltp - &front;
            ordering.emplace_back(ordering_item);
        }
    }

    std::sort(ordering.begin(), ordering.end(),
              [](const OrderingItem &oi1, const OrderingItem &oi2) { return oi1.print_z < oi2.print_z; });

    std::vector<std::pair<coordf_t, ObjectsLayerToPrint>> layers_to_print;

    // Merge numerically very close Z values.
    for (size_t i = 0; i < ordering.size();)
    {
        // Find the last layer with roughly the same print_z.
        size_t j = i + 1;
        coordf_t zmax = ordering[i].print_z + EPSILON;
        for (; j < ordering.size() && ordering[j].print_z <= zmax; ++j)
            ;
        // Merge into layers_to_print.
        std::pair<coordf_t, ObjectsLayerToPrint> merged;
        // Assign an average print_z to the set of layers with nearly equal print_z.
        merged.first = 0.5 * (ordering[i].print_z + ordering[j - 1].print_z);
        merged.second.assign(print.objects().size(), ObjectLayerToPrint());
        for (; i < j; ++i)
        {
            const OrderingItem &oi = ordering[i];
            assert(merged.second[oi.object_idx].layer() == nullptr);
            merged.second[oi.object_idx] = std::move(per_object[oi.object_idx][oi.layer_idx]);
        }
        layers_to_print.emplace_back(std::move(merged));
    }

    return layers_to_print;
}

// free functions called by GCodeGenerator::do_export()
namespace DoExport
{
//    static void update_print_estimated_times_stats(const GCodeProcessor& processor, PrintStatistics& print_statistics)
//    {
//        const GCodeProcessorResult& result = processor.get_result();
//        print_statistics.estimated_normal_print_time = get_time_dhms(result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time);
//        print_statistics.estimated_silent_print_time = processor.is_stealth_time_estimator_enabled() ?
//            get_time_dhms(result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].time) : "N/A";
//    }

static void update_print_estimated_stats(const GCodeProcessor &processor, const std::vector<Extruder> &extruders,
                                         PrintStatistics &print_statistics)
{
    const GCodeProcessorResult &result = processor.get_result();
    print_statistics.normal_print_time_seconds =
        result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time;
    print_statistics.silent_print_time_seconds =
        result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].time;
    print_statistics.estimated_normal_print_time = get_time_dhms(print_statistics.normal_print_time_seconds);
    print_statistics.estimated_silent_print_time = processor.is_stealth_time_estimator_enabled()
                                                       ? get_time_dhms(print_statistics.silent_print_time_seconds)
                                                       : "N/A";

    // update filament statictics
    double total_extruded_volume = 0.0;
    double total_used_filament = 0.0;
    double total_weight = 0.0;
    double total_cost = 0.0;
    for (auto volume : result.print_statistics.volumes_per_extruder)
    {
        total_extruded_volume += volume.second;

        size_t extruder_id = volume.first;
        auto extruder = std::find_if(extruders.begin(), extruders.end(),
                                     [extruder_id](const Extruder &extr) { return extr.id() == extruder_id; });
        if (extruder == extruders.end())
            continue;

        double s = PI * sqr(0.5 * extruder->filament_diameter());
        double weight = volume.second * extruder->filament_density() * 0.001;
        total_used_filament += volume.second / s;
        total_weight += weight;
        total_cost += weight * extruder->filament_cost() * 0.001;
    }

    print_statistics.total_extruded_volume = total_extruded_volume;
    print_statistics.total_used_filament = total_used_filament;
    print_statistics.total_weight = total_weight;
    print_statistics.total_cost = total_cost;

    print_statistics.filament_stats = result.print_statistics.volumes_per_extruder;
}

// if any reserved keyword is found, returns a std::vector containing the first MAX_COUNT keywords found
// into pairs containing:
// first: source
// second: keyword
// to be shown in the warning notification
// The returned vector is empty if no keyword has been found
static std::vector<std::pair<std::string, std::string>> validate_custom_gcode(const Print &print)
{
    static const unsigned int MAX_TAGS_COUNT = 5;
    std::vector<std::pair<std::string, std::string>> ret;

    auto check = [&ret](const std::string &source, const std::string &gcode)
    {
        std::vector<std::string> tags;
        if (GCodeProcessor::contains_reserved_tags(gcode, MAX_TAGS_COUNT, tags))
        {
            if (!tags.empty())
            {
                size_t i = 0;
                while (ret.size() < MAX_TAGS_COUNT && i < tags.size())
                {
                    ret.push_back({source, tags[i]});
                    ++i;
                }
            }
        }
    };

    const GCodeConfig &config = print.config();
    check(_u8L("Start G-code"), config.start_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("End G-code"), config.end_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("Before layer change G-code"), config.before_layer_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("After layer change G-code"), config.layer_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("Tool change G-code"), config.toolchange_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("Between objects G-code (for sequential printing)"), config.between_objects_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("Color Change G-code"), config.color_change_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("Pause Print G-code"), config.pause_print_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
        check(_u8L("Template Custom G-code"), config.template_custom_gcode.value);
    if (ret.size() < MAX_TAGS_COUNT)
    {
        for (const std::string &value : config.start_filament_gcode.values)
        {
            check(_u8L("Filament Start G-code"), value);
            if (ret.size() == MAX_TAGS_COUNT)
                break;
        }
    }
    if (ret.size() < MAX_TAGS_COUNT)
    {
        for (const std::string &value : config.end_filament_gcode.values)
        {
            check(_u8L("Filament End G-code"), value);
            if (ret.size() == MAX_TAGS_COUNT)
                break;
        }
    }
    if (ret.size() < MAX_TAGS_COUNT)
    {
        const CustomGCode::Info &custom_gcode_per_print_z = print.model().custom_gcode_per_print_z();
        for (const auto &gcode : custom_gcode_per_print_z.gcodes)
        {
            check(_u8L("Custom G-code"), gcode.extra);
            if (ret.size() == MAX_TAGS_COUNT)
                break;
        }
    }

    return ret;
}
} // namespace DoExport

GCodeGenerator::GCodeGenerator(const Print *print)
    : m_origin(Vec2d::Zero())
    , m_enable_loop_clipping(true)
    , m_enable_cooling_markers(false)
    , m_enable_extrusion_role_markers(false)
    , m_last_processor_extrusion_role(GCodeExtrusionRole::None)
    , m_layer_count(0)
    , m_layer_index(-1)
    , m_layer(nullptr)
    , m_object_layer_over_raft(false)
    , m_last_extrusion_role(GCodeExtrusionRole::None)
    , m_last_width(0.0f)
    , m_brim_done(false)
    , m_second_layer_things_done(false)
    , m_silent_time_estimator_enabled(false)
    , m_print(print)
{
}

double GCodeGenerator::banded(CalibrationStateId id, double configured) const
{
    const std::optional<double> value = m_calibration_state ? m_calibration_state->value(id) : std::nullopt;
    return value.value_or(configured);
}

// mm: how far a wipe along a wall of a calibration test that sets the retraction by band may run. 0.8 of the body's
// shortest straight stretch from a seam spot, less the outer wall's width of the test's object as it prints, not under
// 0, so the wipe stops short of the corner and the travel after it leaves the object outward.
static std::optional<double> calibration_wipe_limit(const Print &print, const Calibration &calibration)
{
    const std::optional<double> stretch = calibration.resolved().wipe_stretch;
    if (!stretch.has_value())
        return std::nullopt;
    for (const PrintObject *object : print.objects())
    {
        const ModelObject *model_object = object->model_object();
        if (model_object == nullptr || !calibration.owns(model_object->id()) || object->num_printing_regions() == 0)
            continue;
        const double width = object->printing_region(0)
                                 .flow(*object, frExternalPerimeter, object->config().layer_height.value, false)
                                 .width();
        return std::max(0., 0.8 * (*stretch - width));
    }
    // No object of the test prints, so no wipe of it is held
    DBG_COUNT("CAL_STATE_GUARD");
    dbg_log(DBG_PERIMETERS, 0., "CALSTATE", "state=%s why=wipe_no_object", calibration.resolved().swept.c_str());
    return std::nullopt;
}

// Gives the extruder of a calibration test the value its state holds on the layer about to be written: none on the
// object's first layer and on a ridge's layers, so the configuration's. Nothing for a print with no such test.
static void begin_calibration_layer(std::optional<CalibrationBandState> &state, const Print &print, GCodeWriter &writer,
                                    const Layer *object_layer, bool first_layer)
{
    if (!state.has_value() || print.model().calibration() == nullptr)
        return;
    state->begin_layer(object_layer != nullptr ? std::optional<double>(object_layer->slice_z) : std::nullopt,
                       first_layer);
    const int test_extruder = print.model().calibration()->resolved().extruder;
    Extruder *extruder = writer.extruder();
    if (extruder == nullptr || int(extruder->id()) != test_extruder)
    {
        // The check before slicing refuses a test that prints with more than one extruder
        DBG_COUNT("CAL_STATE_TOOL_GUARD");
        dbg_log(DBG_PERIMETERS, 0., "CALSTATE", "tool=%d why=not_the_test_tool",
                extruder != nullptr ? int(extruder->id()) : -1);
        return;
    }
    extruder->set_retract_length(state->value(CalibrationStateId::RetractionLength));
    extruder->set_retract_speed(state->value(CalibrationStateId::RetractionSpeed));
}

void GCodeGenerator::do_export(Print *print, const char *path, GCodeProcessorResult *result,
                               ThumbnailsGeneratorCallback thumbnail_cb)
{
    CNumericLocalesSetter locales_setter;

    // Does the file exist? If so, we hope that it is still valid.
    {
        PrintStateBase::StateWithTimeStamp state = print->step_state_with_timestamp(psGCodeExport);
        if (!state.enabled || (state.is_done() && boost::filesystem::exists(boost::filesystem::path(path))))
            return;
    }

    // Enabled and either not done, or marked as done while the output file is missing.
    print->set_gcode_export_started();

    // check if any custom gcode contains keywords used by the gcode processor to
    // produce time estimation and gcode toolpaths
    std::vector<std::pair<std::string, std::string>> validation_res = DoExport::validate_custom_gcode(*print);
    if (!validation_res.empty())
    {
        std::string reports;
        for (const auto &[source, keyword] : validation_res)
        {
            reports += source + ": \"" + keyword + "\"\n";
        }
        print->active_step_add_warning(
            PrintStateBase::WarningLevel::NON_CRITICAL,
            _u8L("In the custom G-code were found reserved keywords:") + "\n" + reports +
                _u8L("This may cause problems in g-code visualization and printing time estimation."));
    }

    BOOST_LOG_TRIVIAL(info) << "Exporting G-code..." << log_memory_info();
    PerfStageTimer gx_timer;
    gx_timer.reset();

    // Remove the old g-code if it exists.
    boost::nowide::remove(path);

    // No longer need temp file path since we're using memory-based processing

    // m_processor still needs the path for some internal tracking, but we won't create the file
    m_processor.initialize(path);
    m_processor.set_print(print);
#ifdef PREFLIGHT_PYTHON_PREPROCESSOR
    m_processor.set_preprocessing_consent(print->preprocessing_consent());
    m_processor.set_preprocessing_category_order(print->preprocessing_category_order());
    m_processor.set_project_dir(print->project_dir());
    m_processor.set_preprocessing_timeout_seconds(print->preprocessing_timeout_seconds());
#endif
    m_processor.get_binary_data() = bgcode::binarize::BinaryData();

    // Create GCodeOutputStream without a file
    GCodeOutputStream file(nullptr, m_processor);
    // No need to check is_open() since we're not using a file

    // Virtual file mode: G-code is processed in-memory instead of writing to disk
    file.enable_gcode_object();

    try
    {
        this->_do_export(*print, file, thumbnail_cb);
        file.flush();
        if (file.is_error())
        {
            file.close();
            // No temp file to remove since we're using memory-based processing
            throw Luminary::RuntimeError(format(_u8L("G-code export to %1% failed\nIs the disk full?"), path) + "\n");
        }
    }
    catch (std::exception &)
    {
        // Rethrow on any exception. std::runtime_exception and CanceledException are expected to be thrown.
        // Close and remove the file.
        file.close();
        // No temp file to remove since we're using memory-based processing
        throw;
    }
    file.close();

    if (!m_placeholder_parser_integration.failed_templates.empty())
    {
        // G-code export proceeded, but some of the PlaceholderParser substitutions failed.
        // path is empty in virtual-file mode; do not print a blank destination.
        std::string msg = (path == nullptr || *path == '\0')
                              ? _u8L("G-code export failed due to invalid custom G-code sections:") + "\n\n"
                              : format(_u8L("G-code export to %1% failed due to invalid custom G-code sections:"),
                                       path) +
                                    "\n\n";
        for (const auto &name_and_error : m_placeholder_parser_integration.failed_templates)
            msg += name_and_error.first + "\n" + name_and_error.second + "\n";
        // The two markers are passed as arguments so the message quotes the exact text written into the G-code.
        msg += "\n" + format(_u8L("The error messages are enclosed between\n        %1%\nand\n        %2%\nin the "
                                  "G-code output for all macro processing errors."),
                             "!!!!! Failed to process the custom G-code template ...",
                             "!!!!! End of an error report for the custom G-code template ...");
        throw Luminary::PlaceholderParserError(msg);
    }

    gx_timer.stage("gcode: _do_export (generation)");
    BOOST_LOG_TRIVIAL(debug) << "Start processing gcode, " << log_memory_info();

    if (GCodeObject *gco = file.release_gcode_object())
        m_processor.set_gcode_object(gco);

    gx_timer.stage("gcode: initialize_result_moves");
    // Post-process the G-code to update time stamps.
    m_processor.finalize(true);
    gx_timer.stage("gcode: processor.finalize");

    // The realised check's warning of this export; none for a print with no calibration
    print->set_calibration_realised_warning(std::nullopt);

    // A calibration test is refused when its finished text does not print a band's value, or cannot be read for it:
    // the caller's result keeps nothing of this export
    if (print->model().calibration() != nullptr)
    {
        const GCodeObject *finished = m_processor.get_result().gcode_object;
        const std::string_view text = finished != nullptr ? std::string_view(finished->text_buffer())
                                                          : std::string_view();
        std::optional<CalibrationCause> warning;
        if (std::optional<CalibrationCause> cause = check_calibration_realised(*print, text, &warning);
            cause.has_value())
        {
            if (result != nullptr)
                result->reset();
            // The check refuses with one of its two codes
            if (cause->code == CalibrationCode::realised_mismatch)
                DBG_COUNT("CAL_REALISED_MISMATCH");
            else
                DBG_COUNT("CAL_REALISED_UNREADABLE");
            const std::string sentence = calibration_refusal_text(*cause);
            throw CalibrationRefused(std::move(*cause), sentence);
        }
        print->set_calibration_realised_warning(std::move(warning));
    }

    //    DoExport::update_print_estimated_times_stats(m_processor, print->print_statistics());
    DoExport::update_print_estimated_stats(m_processor, m_writer.extruders(), print->print_statistics());
    if (result != nullptr)
    {
        *result = std::move(m_processor.extract_result());
        // set the filename to the correct value
        if (path && strlen(path) > 0)
        {
            result->filename = path;
        }
        else
        {
            result->filename = "";
        }
    }
    gx_timer.stage("gcode: extract_result + stats");
    BOOST_LOG_TRIVIAL(debug) << "Finished processing gcode, " << log_memory_info();

// Force garbage collection and heap compaction
#ifdef _WIN32
    // Windows-specific heap compaction
    _heapmin();
#endif
    gx_timer.stage("gcode: heap compaction");

    // Write the post-processed G-code as TEXT to the output file.
    // Always write text here - callers handle binarization after post-processing scripts run.
    // Use the external result if provided, otherwise pull from the processor's internal result (CLI mode).
    if (path != nullptr && strlen(path) > 0)
    {
        const GCodeProcessorResult &write_result = result ? *result : m_processor.get_result();
        if (write_result.gcode_object)
        {
            FILE *output_file = boost::nowide::fopen(path, "wb");
            if (output_file == nullptr)
                throw Luminary::RuntimeError(format(_u8L("Cannot open output file for writing: %1%"), path));

            const std::string &buf = write_result.gcode_object->text_buffer();
            size_t written = fwrite(buf.c_str(), 1, buf.size(), output_file);
            bool write_error = (written != buf.size()) || ferror(output_file);
            fclose(output_file);

            if (write_error)
            {
                boost::nowide::remove(path);
                throw Luminary::RuntimeError(format(_u8L("Failed to write G-code to %1%\nIs the disk full?"), path));
            }
        }
    }
    gx_timer.stage("gcode: file write");

    BOOST_LOG_TRIVIAL(info) << "Exporting G-code finished" << log_memory_info();
    print->set_gcode_export_done();
}

std::vector<const PrintInstance *> chain_print_object_instances(const Print &print)
{
    // Order objects using a nearest neighbor search.
    Points object_reference_points;
    std::vector<std::pair<size_t, size_t>> instances;
    for (size_t i = 0; i < print.objects().size(); ++i)
    {
        const PrintObject &object = *print.objects()[i];
        for (size_t j = 0; j < object.instances().size(); ++j)
        {
            // Sliced PrintObjects are centered, object.instances()[j].shift is the center of the PrintObject in G-code coordinates.
            object_reference_points.emplace_back(object.instances()[j].shift);
            instances.emplace_back(i, j);
        }
    }
    std::vector<size_t> ordered = chain_points(object_reference_points);
    // Every layer prints the instances in this one order, so each keeps one full tour between its layers,
    // and the last instance of a layer is followed by the first of the next: shortened as a closed tour,
    // the order brings the last instance back beside the first instead of across the plate.
    improve_closed_tour(object_reference_points, ordered);
    std::vector<const PrintInstance *> out;
    out.reserve(instances.size());
    for (size_t idx : ordered)
    {
        const std::pair<size_t, size_t> &inst = instances[idx];
        out.emplace_back(&print.objects()[inst.first]->instances()[inst.second]);
    }
    return out;
}

// free functions called by GCodeGenerator::_do_export()
namespace DoExport
{
static void init_gcode_processor(const PrintConfig &config, GCodeProcessor &processor,
                                 bool &silent_time_estimator_enabled, size_t preview_detail_threshold = 10'000'000)
{
    silent_time_estimator_enabled = (config.gcode_flavor == gcfMarlinLegacy ||
                                     config.gcode_flavor == gcfMarlinFirmware) &&
                                    config.silent_mode;
    processor.reset();
    processor.initialize_result_moves();
    processor.apply_config(config);
    processor.enable_stealth_time_estimator(silent_time_estimator_enabled);
    processor.set_preview_detail_threshold(preview_detail_threshold);
}

static void init_ooze_prevention(const Print &print, OozePrevention &ooze_prevention)
{
    ooze_prevention.enable = print.config().ooze_prevention.value && !print.config().single_extruder_multi_material;
}

// Fill in print_statistics and return formatted string containing filament statistics to be inserted into G-code comment section.
static std::string update_print_stats_and_format_filament_stats(
    const bool has_wipe_tower, const WipeTowerData &wipe_tower_data, const FullPrintConfig &config,
    const std::vector<Extruder> &extruders, unsigned int initial_extruder_id, int total_toolchanges,
    PrintStatistics &print_statistics, bool export_binary_data, bgcode::binarize::BinaryData &binary_data)
{
    std::string filament_stats_string_out;

    print_statistics.clear();
    print_statistics.total_toolchanges = total_toolchanges;
    print_statistics.initial_extruder_id = initial_extruder_id;
    std::vector<std::string> filament_types;
    if (!extruders.empty())
    {
        std::pair<std::string, unsigned int> out_filament_used_mm(PrintStatistics::FilamentUsedMmMask + " ", 0);
        std::pair<std::string, unsigned int> out_filament_used_cm3(PrintStatistics::FilamentUsedCm3Mask + " ", 0);
        std::pair<std::string, unsigned int> out_filament_used_g(PrintStatistics::FilamentUsedGMask + " ", 0);
        std::pair<std::string, unsigned int> out_filament_cost(PrintStatistics::FilamentCostMask + " ", 0);
        for (const Extruder &extruder : extruders)
        {
            print_statistics.printing_extruders.emplace_back(extruder.id());
            filament_types.emplace_back(config.filament_type.get_at(extruder.id()));

            double used_filament = extruder.used_filament() +
                                   (has_wipe_tower
                                        ? wipe_tower_data.used_filament_until_layer.back().second[extruder.id()]
                                        : 0.f);
            double extruded_volume = extruder.extruded_volume() +
                                     (has_wipe_tower
                                          ? wipe_tower_data.used_filament_until_layer.back().second[extruder.id()] *
                                                extruder.filament_crossection()
                                          : 0.f); // assumes 1.75mm filament diameter
            double filament_weight = extruded_volume * extruder.filament_density() * 0.001;
            double filament_cost = filament_weight * extruder.filament_cost() * 0.001;
            auto append = [&extruder](std::pair<std::string, unsigned int> &dst, const char *tmpl, double value)
            {
                assert(is_decimal_separator_point());
                while (dst.second < extruder.id())
                {
                    // Fill in the non-printing extruders with zeros.
                    dst.first += (dst.second > 0) ? ", 0" : "0";
                    ++dst.second;
                }
                if (dst.second > 0)
                    dst.first += ", ";
                char buf[64];
                sprintf(buf, tmpl, value);
                dst.first += buf;
                ++dst.second;
            };
            if (!export_binary_data)
            {
                append(out_filament_used_mm, "%.2lf", used_filament);
                append(out_filament_used_cm3, "%.2lf", extruded_volume * 0.001);
            }
            if (filament_weight > 0.)
            {
                print_statistics.total_weight = print_statistics.total_weight + filament_weight;
                if (!export_binary_data)
                    append(out_filament_used_g, "%.2lf", filament_weight);
                if (filament_cost > 0.)
                {
                    print_statistics.total_cost = print_statistics.total_cost + filament_cost;
                    if (!export_binary_data)
                        append(out_filament_cost, "%.2lf", filament_cost);
                }
            }
            print_statistics.total_used_filament += used_filament;
            print_statistics.total_extruded_volume += extruded_volume;
            print_statistics.total_wipe_tower_filament += has_wipe_tower ? used_filament - extruder.used_filament()
                                                                         : 0.;
            print_statistics.total_wipe_tower_filament_weight += has_wipe_tower
                                                                     ? (extruded_volume - extruder.extruded_volume()) *
                                                                           extruder.filament_density() * 0.001
                                                                     : 0.;
            print_statistics.total_wipe_tower_cost += has_wipe_tower ? (extruded_volume - extruder.extruded_volume()) *
                                                                           extruder.filament_density() * 0.001 *
                                                                           extruder.filament_cost() * 0.001
                                                                     : 0.;
        }

        if (!export_binary_data)
        {
            filament_stats_string_out += out_filament_used_mm.first;
            filament_stats_string_out += "\n" + out_filament_used_cm3.first;
            if (out_filament_used_g.second)
                filament_stats_string_out += "\n" + out_filament_used_g.first;
            if (out_filament_cost.second)
                filament_stats_string_out += "\n" + out_filament_cost.first;
        }
        print_statistics.initial_filament_type = config.filament_type.get_at(initial_extruder_id);
        std::sort(filament_types.begin(), filament_types.end());
        print_statistics.printing_filament_types = filament_types.front();
        for (size_t i = 1; i < filament_types.size(); ++i)
        {
            print_statistics.printing_filament_types += ",";
            print_statistics.printing_filament_types += filament_types[i];
        }
    }
    return filament_stats_string_out;
}
} // namespace DoExport

// Produce a vector of PrintObjects in the order of their respective ModelObjects in print.model().
std::vector<const PrintInstance *> sort_object_instances_by_model_order(const Print &print)
{
    // Build up map from ModelInstance* to PrintInstance*
    std::vector<std::pair<const ModelInstance *, const PrintInstance *>> model_instance_to_print_instance;
    model_instance_to_print_instance.reserve(print.num_object_instances());
    for (const PrintObject *print_object : print.objects())
        for (const PrintInstance &print_instance : print_object->instances())
            model_instance_to_print_instance.emplace_back(print_instance.model_instance, &print_instance);
    std::sort(model_instance_to_print_instance.begin(), model_instance_to_print_instance.end(),
              [](auto &l, auto &r) { return l.first < r.first; });

    std::vector<const PrintInstance *> instances;
    instances.reserve(model_instance_to_print_instance.size());
    for (const ModelObject *model_object : print.model().objects)
        for (const ModelInstance *model_instance : model_object->instances)
        {
            auto it = std::lower_bound(model_instance_to_print_instance.begin(), model_instance_to_print_instance.end(),
                                       std::make_pair(model_instance, nullptr),
                                       [](auto &l, auto &r) { return l.first < r.first; });
            if (it != model_instance_to_print_instance.end() && it->first == model_instance)
                instances.emplace_back(it->second);
        }
    return instances;
}

static inline bool arc_welder_enabled(const PrintConfig &print_config)
{
    return false;
}

// The G-code resolution is an object setting; plate paths (skirt, brim) take the project's.
static inline GCode::SmoothPathCache::InterpolationParameters interpolation_parameters(
    const PrintConfig &print_config, const PrintObjectConfig &object_config)
{
    return {scaled<double>(object_config.gcode_resolution.value),
            arc_welder_enabled(print_config) ? Geometry::ArcWelder::default_arc_length_percent_tolerance : 0};
}

static inline GCode::SmoothPathCache smooth_path_interpolate_global(const Print &print)
{
    const GCode::SmoothPathCache::InterpolationParameters interpolation_params =
        interpolation_parameters(print.config(), print.default_object_config());
    GCode::SmoothPathCache out;
    out.interpolate_add(print.skirt(), interpolation_params);
    out.interpolate_add(print.brim(), interpolation_params);
    return out;
}

static inline bool is_mk2_or_mk3(const std::string &printer_model)
{
    if (boost::starts_with(printer_model, "MK2"))
    {
        return true;
    }
    else if (boost::starts_with(printer_model, "MK3") && (printer_model.size() <= 3 || printer_model[3] != '.'))
    {
        // Ignore MK3.5 and MK3.9.
        return true;
    }

    return false;
}

static inline std::optional<std::string> find_M84(const std::string &gcode)
{
    std::istringstream gcode_is(gcode);
    std::string gcode_line;
    while (std::getline(gcode_is, gcode_line))
    {
        boost::trim(gcode_line);

        if (gcode_line == "M84" || boost::starts_with(gcode_line, "M84 ") || boost::starts_with(gcode_line, "M84;"))
        {
            return gcode_line;
        }
    }

    return std::nullopt;
}

void GCodeGenerator::_do_export(Print &print, GCodeOutputStream &file, ThumbnailsGeneratorCallback thumbnail_cb)
{
    PerfStageTimer pf_export;
    pf_export.reset();

    const bool export_to_binary_gcode = print.full_print_config().option<ConfigOptionBool>("binary_gcode")->value;

    std::string prepared_by_info;
    if (const char *extras = boost::nowide::getenv("PREFLIGHT_PREPARED_BY_INFO"); extras)
    {
        std::string str(extras);
        if (str.size() < 50 &&
            std::all_of(str.begin(), str.end(), [](char c) { return c < 127 && c != '\n' && c != '\r'; }))
            prepared_by_info = extras;
        else
        {
            BOOST_LOG_TRIVIAL(error) << "Value in PREFLIGHT_PREPARED_BY_INFO env variable is invalid. Closing.";
            std::terminate();
        }
    }

    // if exporting gcode in binary format:
    // we generate here the data to be passed to the post-processor, who is responsible to export them to file
    // 1) generate the thumbnails
    // 2) collect the config data
    if (export_to_binary_gcode)
    {
        bgcode::binarize::BinaryData &binary_data = m_processor.get_binary_data();

        // Unit tests or command line slicing may not define "thumbnails" or "thumbnails_format".
        // If "thumbnails_format" is not defined, export to PNG.
        auto [thumbnails, errors] = GCodeThumbnails::make_and_check_thumbnail_list(print.full_print_config());

        // A bad thumbnail entry is a non-blocking breadcrumb on the Prepare screen, not a hard export error.
        if (errors != enum_bitmask<ThumbnailError>())
            print.active_step_add_warning(PrintStateBase::WarningLevel::NON_CRITICAL,
                                          _u8L("Some G-code thumbnail entries are invalid and were skipped:") +
                                              GCodeThumbnails::get_error_string(errors));

        if (!thumbnails.empty())
            GCodeThumbnails::generate_binary_thumbnails(thumbnail_cb, binary_data.thumbnails, thumbnails,
                                                        [&print]() { print.throw_if_canceled(); });

        // file data
        binary_data.file_metadata.raw_data.emplace_back("Producer", std::string(PREFLIGHT_APP_NAME) + " " +
                                                                        std::string(PREFLIGHT_VERSION));
        binary_data.file_metadata.raw_data.emplace_back("Produced on", Utils::utc_timestamp());
        if (!prepared_by_info.empty())
            binary_data.file_metadata.raw_data.emplace_back("Prepared by", prepared_by_info);

        // config data
        encode_full_config(*m_print, binary_data.slicer_metadata.raw_data);

        // printer data - this section contains duplicates from the slicer metadata
        // that we just created. Find and copy the entries that we want to duplicate.
        const auto &slicer_metadata = binary_data.slicer_metadata.raw_data;
        const std::vector<std::string> keys_to_duplicate = {"printer_model",   "filament_type",    "filament_abrasive",
                                                            "nozzle_diameter", "nozzle_high_flow", "bed_temperature",
                                                            "brim_width",      "fill_density",     "layer_height",
                                                            "temperature",     "ironing",          "support_material",
                                                            "extruder_colour"};
        assert(std::is_sorted(slicer_metadata.begin(), slicer_metadata.end(),
                              [](const auto &a, const auto &b) { return a.first < b.first; }));
        for (const std::string &key : keys_to_duplicate)
        {
            auto it = std::lower_bound(slicer_metadata.begin(), slicer_metadata.end(), std::make_pair(key, 0),
                                       [](const auto &a, const auto &b) { return a.first < b.first; });
            if (it != slicer_metadata.end() && it->first == key)
                binary_data.printer_metadata.raw_data.emplace_back(*it);
        }
    }

    pf_export.stage("  export: binary/thumbnail setup");

    // modifies m_silent_time_estimator_enabled
    DoExport::init_gcode_processor(print.config(), m_processor, m_silent_time_estimator_enabled,
                                   m_preview_detail_threshold);

    if (!print.config().gcode_substitutions.values.empty())
    {
        m_find_replace = make_unique<GCodeFindReplace>(print.config());
        file.set_find_replace(m_find_replace.get(), false);
    }

    // resets analyzer's tracking data
    m_last_height = 0.f;
    m_last_layer_z = 0.f;
    m_max_layer_z = 0.f;
    m_last_width = 0.f;
    m_assumed_start_z.reset();
    m_last_region_area = 0.f;
    m_last_fill_pattern = -1;

    // How many times will be change_layer() called?
    // change_layer() in turn increments the progress bar status.
    m_layer_count = 0;
    try
    {
        if (print.config().complete_objects.value)
        {
            // Add each of the object's layers separately.
            for (auto object : print.objects())
            {
                std::vector<coordf_t> zs;
                zs.reserve(object->layers().size() + object->support_layers().size());
                for (auto layer : object->layers())
                    zs.push_back(layer->print_z);
                for (auto layer : object->support_layers())
                    zs.push_back(layer->print_z);
                std::sort(zs.begin(), zs.end());
                m_layer_count += (unsigned int) (object->instances().size() *
                                                 (std::unique(zs.begin(), zs.end()) - zs.begin()));
            }
        }
    }
    catch (const std::exception &)
    {
        throw;
    }
    catch (...)
    {
        throw;
    }
    print.throw_if_canceled();

    m_enable_cooling_markers = true;
    this->apply_print_config(print.config());
    // On a firmware with one acceleration command a travel's value stays in force for the extrusions after it. A
    // travel acceleration is written only where a print acceleration is written before every extrusion: where Default
    // acceleration is above 0 for the project and for every object. A refused travel acceleration is counted and
    // warned about here, outside the text-only blocks below, so that a binary export does it too.
    m_writer.allow_shared_travel_acceleration(print_acceleration_gap(print) == PrintAccelerationGap::None);
    switch (refused_travel_acceleration(print))
    {
    case PrintAccelerationGap::Whole:
        DBG_COUNT("TRAVEL_ACCEL_NOT_WRITTEN_WHOLE");
        print.active_step_add_warning(
            PrintStateBase::WarningLevel::NON_CRITICAL,
            _u8L("Travel acceleration is not in use. This printer's firmware uses a combined acceleration for "
                 "printing and travel. Default acceleration is currently set to 0, so the printer's own acceleration "
                 "is used throughout. To use Travel acceleration, set Default acceleration as well."));
        break;
    case PrintAccelerationGap::Part:
        DBG_COUNT("TRAVEL_ACCEL_NOT_WRITTEN_PART");
        print.active_step_add_warning(
            PrintStateBase::WarningLevel::NON_CRITICAL,
            _u8L("Travel acceleration is not in use. This printer's firmware uses a combined acceleration for "
                 "printing and travel, and Default acceleration is set to 0. To use Travel acceleration, set Default "
                 "acceleration above 0 for the print and for all objects that have an override value."));
        break;
    case PrintAccelerationGap::None:
        break;
    }
    m_project_flow_ratio = print.default_region_config().print_flow_ratio.value;

    print.throw_if_canceled();

    if (print.config().spiral_vase.value)
        m_spiral_vase = make_unique<SpiralVase>(print.config());

    if (print.config().max_volumetric_extrusion_rate_slope_positive.value > 0 ||
        print.config().max_volumetric_extrusion_rate_slope_negative.value > 0)
        m_pressure_equalizer = make_unique<PressureEqualizer>(print.config());
    m_enable_extrusion_role_markers = (bool) m_pressure_equalizer;

    // The curled-overhang router serves every object that asks for it; the bed is shared.
    if (std::any_of(print.objects().begin(), print.objects().end(),
                    [](const PrintObject *object) { return object->config().avoid_crossing_curled_overhangs; }))
    {
        this->m_avoid_crossing_curled_overhangs.init_bed_shape(get_bed_shape(print.config()));
    }
    if (!export_to_binary_gcode)
    {
        // Write information on the generator.
        try
        {
            std::string header = Luminary::header_generated();
            file.write_format("; %s\n", header.c_str());
            if (!prepared_by_info.empty())
            {
                file.write_format("; prepared by %s\n", prepared_by_info.c_str());
            }
            file.write_format("\n");
        }
        catch (const std::exception &)
        {
            throw;
        }
        catch (...)
        {
            throw;
        }
    }

    // A calibration test's id and version, then its run's line with ten zeros, which the export or the send that
    // takes the run's number writes over; in text and in binary mode, for no other print
    if (const CalibrationPtr &calibration = print.model().calibration(); calibration != nullptr)
    {
        file.write(calibration_gcode_mark(*calibration));
        // The test's schedule writes its value on each layer; none for a test that sweeps no action
        m_calibration_schedule = CalibrationSchedule::make(calibration, print.config().gcode_flavor);
        // The value a test sets by band on each layer, and how far its wipe along a wall may run
        m_calibration_state = CalibrationBandState::make(calibration);
        m_calibration_wipe_limit = m_calibration_state ? calibration_wipe_limit(print, *calibration) : std::nullopt;
    }
    else
    {
        m_calibration_schedule.reset();
        m_calibration_state.reset();
        m_calibration_wipe_limit.reset();
    }

    if (!export_to_binary_gcode)
    {
        // if exporting gcode in ascii format, generate the thumbnails here
        auto [thumbnails, errors] = GCodeThumbnails::make_and_check_thumbnail_list(print.full_print_config());

        // A bad thumbnail entry is a non-blocking breadcrumb on the Prepare screen, not a hard export error.
        if (errors != enum_bitmask<ThumbnailError>())
            print.active_step_add_warning(PrintStateBase::WarningLevel::NON_CRITICAL,
                                          _u8L("Some G-code thumbnail entries are invalid and were skipped:") +
                                              GCodeThumbnails::get_error_string(errors));

        if (!thumbnails.empty())
        {
            try
            {
                GCodeThumbnails::export_thumbnails_to_file(
                    thumbnail_cb, thumbnails, [&file](const char *sz) { file.write(sz); },
                    [&print]() { print.throw_if_canceled(); });
            }
            catch (const std::exception &)
            {
                throw;
            }
        }
    }

    // Write notes (content of the Print Settings tab -> Notes); empty notes write no line
    if (!print.config().notes.value.empty())
    {
        std::list<std::string> lines;
        try
        {
            const std::string &notes = print.config().notes.value;
            boost::split(lines, notes, boost::is_any_of("\n"), boost::token_compress_off);
        }
        catch (const std::exception &)
        {
            throw;
        }
        for (auto line : lines)
        {
            // Remove the trailing '\r' from the '\r\n' sequence.
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            file.write_format("; %s\n", line.c_str());
        }
        if (!lines.empty())
            file.write("\n");
    }
    print.throw_if_canceled();

    assert(!print.config().first_layer_height.percent);
    const double first_layer_height = print.config().first_layer_height.value;

    // adds tags for time estimators
    if (print.config().remaining_times.value)
        file.write_format(";%s\n",
                          GCodeProcessor::reserved_tag(GCodeProcessor::ETags::First_Line_M73_Placeholder).c_str());

    // Starting now, the G-code find / replace post-processor will be enabled.
    file.find_replace_enable();

    // Prepare the helper object for replacing placeholders in custom G-code and output filename.
    m_placeholder_parser_integration.parser = print.placeholder_parser();
    m_placeholder_parser_integration.parser.update_timestamp();
    // In custom G-code, z_offset is the whole offset applied to the print (the printer's plus the
    // installed bed type's), so a start G-code written before bed types existed keeps its meaning
    m_placeholder_parser_integration.parser.set("z_offset", this->total_z_offset());
    m_placeholder_parser_integration.context.rng = std::mt19937(
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    // Enable passing global variables between PlaceholderParser invocations.
    m_placeholder_parser_integration.context.global_config = std::make_unique<DynamicConfig>();
    print.update_object_placeholders(m_placeholder_parser_integration.parser.config_writable(), ".gcode");

    // Get optimal tool ordering to minimize tool switches of a multi-exruder print.
    // For a print by objects, find the 1st printing object.
    ToolOrdering tool_ordering;
    unsigned int initial_extruder_id = (unsigned int) -1;
    unsigned int final_extruder_id = (unsigned int) -1;
    bool has_wipe_tower = false;
    std::vector<const PrintInstance *> print_object_instances_ordering;
    std::vector<const PrintInstance *>::const_iterator print_object_instance_sequential_active;
    m_sequential_unnamed_tools.clear();
    if (print.config().complete_objects.value)
    {
        // Order object instances for sequential print.
        print_object_instances_ordering = sort_object_instances_by_model_order(print);
        //        print_object_instances_ordering = sort_object_instances_by_max_z(print);
        // Find the 1st printing object, find its tool ordering and the initial extruder ID.
        print_object_instance_sequential_active = print_object_instances_ordering.begin();
        for (; print_object_instance_sequential_active != print_object_instances_ordering.end();
             ++print_object_instance_sequential_active)
        {
            tool_ordering = ToolOrdering(*(*print_object_instance_sequential_active)->print_object,
                                         initial_extruder_id);
            if ((initial_extruder_id = tool_ordering.first_extruder()) != static_cast<unsigned int>(-1))
                break;
        }
        if (initial_extruder_id == static_cast<unsigned int>(-1))
            // No object to print was found, cancel the G-code export.
            throw Luminary::SlicingError(_u8L("No extrusions were generated for objects."));
        // We don't allow switching of extruders per layer by Model::custom_gcode_per_print_z in sequential mode.
        // The writer holds the tools the regions name and every tool the orderings of the print select, so a tool
        // that an ordering takes for what a layer holds and no region names still has its own entry.
        std::vector<const void *> objects;
        objects.reserve(print_object_instances_ordering.size());
        for (const PrintInstance *instance : print_object_instances_ordering)
            objects.push_back(instance->print_object);
        const auto build = [&print_object_instances_ordering](size_t i, unsigned int previous_tool)
        {
            const ToolOrdering ordering(*print_object_instances_ordering[i]->print_object, previous_tool);
            return ToolOrderingSummary{ordering.first_extruder(), ordering.last_extruder(), ordering.all_extruders()};
        };
        const std::vector<unsigned int> named = print.extruders();
        std::vector<unsigned int> unnamed;
        const std::vector<unsigned int> selected = sequential_ordering_extruders(objects, build);
        std::vector<unsigned int> writer_tools = sequential_writer_extruders(named, selected, &unnamed);
        for (size_t i = 0; i < unnamed.size(); ++i)
            DBG_COUNT("SEQUENTIAL_TOOL_NOT_NAMED");
        // Validation refuses the wipe tower in a sequential print whose regions name more than one tool; a print
        // whose orderings select more than one tool is refused the same way, as no tower is built in a sequential
        // print.
        if (print.has_wipe_tower() && selected.size() > 1)
        {
            DBG_COUNT("SEQUENTIAL_WIPE_TOWER_REFUSED");
            throw Luminary::SlicingError(
                _u8L("The Wipe Tower is currently not supported for multimaterial sequential prints."));
        }
        this->set_extruders(writer_tools);
        m_sequential_unnamed_tools = unnamed;
        DBG_COUNT_ADD("SEQUENTIAL_WRITER_TOOLS", writer_tools.size());
        throw_if_ordering_tool_not_in_writer(m_writer, tool_ordering);
    }
    else
    {
        // Find tool ordering for all the objects at once, and the initial extruder ID.
        // If the tool ordering has been pre-calculated by Print class for wipe tower already, reuse it.
        tool_ordering = print.tool_ordering();
        tool_ordering.assign_custom_gcodes(print);
        if (tool_ordering.all_extruders().empty())
            // No object to print was found, cancel the G-code export.
            throw Luminary::SlicingError(_u8L("No extrusions were generated for objects."));
        has_wipe_tower = print.has_wipe_tower() && tool_ordering.has_wipe_tower();
        initial_extruder_id = (has_wipe_tower && !print.config().single_extruder_multi_material_priming)
                                  ?
                                  // The priming towers will be skipped.
                                  tool_ordering.all_extruders().back()
                                  :
                                  // Don't skip the priming towers.
                                  tool_ordering.first_extruder();
        // In non-sequential print, the printing extruders may have been modified by the extruder switches stored in Model::custom_gcode_per_print_z.
        // Therefore initialize the printing extruders from there.
        this->set_extruders(tool_ordering.all_extruders());
        // Order object instances using a nearest neighbor search.
        print_object_instances_ordering = chain_print_object_instances(print);
        m_layer_count = tool_ordering.layer_tools().size();
    }
    if (initial_extruder_id == (unsigned int) -1)
    {
        // Nothing to print!
        initial_extruder_id = 0;
        final_extruder_id = 0;
    }
    else
    {
        final_extruder_id = tool_ordering.last_extruder();
        assert(final_extruder_id != (unsigned int) -1);
    }
    print.throw_if_canceled();

    m_cooling_buffer = make_unique<CoolingBuffer>(*this);
    m_cooling_buffer->set_current_extruder(initial_extruder_id);
    if (m_pressure_equalizer)
        m_pressure_equalizer->set_current_extruder(initial_extruder_id);

    // Emit machine envelope limits for the Marlin firmware.
    this->print_machine_envelope(file, print);

    // Label all objects so printer knows about them since the start.
    m_label_objects.init(print.objects(), print.config().gcode_label_objects, print.config().gcode_flavor);
    file.write(m_label_objects.all_objects_header());

    // Update output variables after the extruders were initialized.
    m_placeholder_parser_integration.init(m_writer);
    // Let the start-up script prime the 1st printing tool.
    this->placeholder_parser().set("initial_tool", initial_extruder_id);
    this->placeholder_parser().set("initial_extruder", initial_extruder_id);
    this->placeholder_parser().set("current_extruder", initial_extruder_id);
    //Set variable for total layer count so it can be used in custom gcode.
    this->placeholder_parser().set("total_layer_count", m_layer_count);
    // Useful for sequential prints.
    this->placeholder_parser().set("current_object_idx", 0);
    // For the start / end G-code to do the priming and final filament pull in case there is no wipe tower provided.
    this->placeholder_parser().set("has_wipe_tower", has_wipe_tower);
    this->placeholder_parser().set("has_single_extruder_multi_material_priming",
                                   has_wipe_tower && print.config().single_extruder_multi_material_priming);
    this->placeholder_parser().set("total_toolchanges", tool_ordering.toolchanges_count());
    {
        BoundingBoxf bbox(print.config().bed_shape.values);
        assert(bbox.defined);
        if (!bbox.defined)
            // This should not happen, but let's make the compiler happy.
            bbox.min = bbox.max = Vec2d::Zero();
        this->placeholder_parser().set("print_bed_min", new ConfigOptionFloats({bbox.min.x(), bbox.min.y()}));
        this->placeholder_parser().set("print_bed_max", new ConfigOptionFloats({bbox.max.x(), bbox.max.y()}));
        this->placeholder_parser().set("print_bed_size", new ConfigOptionFloats({bbox.size().x(), bbox.size().y()}));
    }
    {
        // Convex hull of the 1st layer extrusions, for bed leveling and placing the initial purge line.
        // It encompasses the object extrusions, support extrusions, skirt, brim, wipe tower.
        // It does NOT encompass user extrusions generated by custom G-code,
        // therefore it does NOT encompass the initial purge line.
        // It does NOT encompass MMU/MMU2 starting (wipe) areas.
        auto pts = std::make_unique<ConfigOptionPoints>();
        pts->values.reserve(print.first_layer_convex_hull().size());
        for (const Point &pt : print.first_layer_convex_hull().points)
            pts->values.emplace_back(unscale(pt));
        BoundingBoxf bbox(pts->values);
        this->placeholder_parser().set("first_layer_print_convex_hull", pts.release());
        this->placeholder_parser().set("first_layer_print_min", new ConfigOptionFloats({bbox.min.x(), bbox.min.y()}));
        this->placeholder_parser().set("first_layer_print_max", new ConfigOptionFloats({bbox.max.x(), bbox.max.y()}));
        this->placeholder_parser().set("first_layer_print_size",
                                       new ConfigOptionFloats({bbox.size().x(), bbox.size().y()}));
        this->placeholder_parser().set("num_extruders", int(print.config().nozzle_diameter.values.size()));
        // PlaceholderParser currently substitues non-existent vector values with the zero'th value, which is harmful in the case of "is_extruder_used[]"
        // as Slicer may lie about availability of such non-existent extruder.
        // We rather sacrifice 256B of memory before we change the behavior of the PlaceholderParser, which should really only fill in the non-existent
        // vector elements for filament parameters.
        std::vector<unsigned char> is_extruder_used(std::max(size_t(255), print.config().nozzle_diameter.size()), 0);
        for (unsigned int extruder_id : tool_ordering.all_extruders())
            is_extruder_used[extruder_id] = true;
        this->placeholder_parser().set("is_extruder_used", new ConfigOptionBools(is_extruder_used));
    }

    // Enable ooze prevention if configured so.
    DoExport::init_ooze_prevention(print, m_ooze_prevention);

    const std::string start_gcode = this->_process_start_gcode(print, initial_extruder_id);

    this->_print_first_layer_chamber_temperature(file, print, start_gcode,
                                                 config().chamber_temperature.get_at(initial_extruder_id), false,
                                                 false);
    this->_print_first_layer_bed_temperature(file, print, start_gcode, initial_extruder_id, true);
    this->_print_first_layer_extruder_temperatures(file, print, start_gcode, initial_extruder_id, false);

    // adds tag for processor
    file.write_format(";%s%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role).c_str(),
                      gcode_extrusion_role_to_string(GCodeExtrusionRole::Custom).c_str());

    // Write the custom start G-code
    file.writeln(start_gcode);

    this->_print_first_layer_extruder_temperatures(file, print, start_gcode, initial_extruder_id, true);
    this->_print_first_layer_chamber_temperature(file, print, start_gcode,
                                                 config().chamber_minimal_temperature.get_at(initial_extruder_id), true,
                                                 false);
    this->_print_first_layer_chamber_temperature(file, print, start_gcode,
                                                 config().chamber_temperature.get_at(initial_extruder_id), false,
                                                 false);
    print.throw_if_canceled();

    // Set other general things.
    file.write(this->preamble());

    print.throw_if_canceled();

    // Collect custom seam data from all objects.
    std::function<void(void)> throw_if_canceled_func = [&print]()
    {
        print.throw_if_canceled();
    };

    // A calibration test's print finds its seam line's paint within the test's own reach
    const Seams::Params params{calibration_seam_params(Seams::Placer::get_params(), print.model())};
    pf_export.stage("  export: init (config/tool ordering)");

    m_seam_placer.init(print.objects(), params, throw_if_canceled_func);
    pf_export.stage("  export: seam_placer.init");

    if (!(has_wipe_tower && print.config().single_extruder_multi_material_priming))
    {
        // Set initial extruder only after custom start G-code.
        // Skipped when the extruder is primed on the multi-material priming towers at the edge of the print bed.
        file.write(this->set_extruder(initial_extruder_id, 0.));
    }

    GCode::SmoothPathCache smooth_path_cache_global = smooth_path_interpolate_global(print);
    pf_export.stage("  export: smooth_path_global + preamble");

    // Do all objects for each layer.
    this->prebuild_role_indexes(print);
    pf_export.stage("  export: role index prepass");
    if (print.config().complete_objects.value)
    {
        size_t finished_objects = 0;
        const PrintObject *prev_object = (*print_object_instance_sequential_active)->print_object;
        for (; print_object_instance_sequential_active != print_object_instances_ordering.end();
             ++print_object_instance_sequential_active)
        {
            const PrintObject &object = *(*print_object_instance_sequential_active)->print_object;
            if (&object != prev_object || tool_ordering.first_extruder() != final_extruder_id)
            {
                tool_ordering = ToolOrdering(object, final_extruder_id);
                unsigned int new_extruder_id = tool_ordering.first_extruder();
                if (new_extruder_id == (unsigned int) -1)
                    // Skip this object.
                    continue;
                throw_if_ordering_tool_not_in_writer(m_writer, tool_ordering);
                initial_extruder_id = new_extruder_id;
                final_extruder_id = tool_ordering.last_extruder();
                assert(final_extruder_id != (unsigned int) -1);
            }
            print.throw_if_canceled();
            this->set_origin(unscale((*print_object_instance_sequential_active)->shift));
            if (finished_objects > 0)
            {
                // Move to the origin position for the copy we're going to print.
                // This happens before Z goes down to layer 0 again, so that no collision happens hopefully.
                m_enable_cooling_markers = false; // we're not filtering these moves through CoolingBuffer
                m_avoid_crossing_perimeters.use_external_mp_once = true;
                file.write(this->retract_and_wipe());
                file.write(m_label_objects.maybe_stop_instance());
                const double last_z{this->writer().get_position().z()};
                file.write(this->writer().travel_to_z_force(last_z, "ensure z position"));
                const double travel_z = std::max(last_z, double(m_max_layer_z));
                file.write(this->writer().travel_to_z_force(travel_z,
                                                            "ensure z position to clear all already printed objects"));
                const Vec3crd from{to_3d(*this->last_position, scaled(travel_z))};
                const Vec3crd to{0, 0, scaled(travel_z)};
                file.write(this->travel_to(from, to, ExtrusionRole::None, "move to origin position for next object",
                                           []() { return ""; }));
                m_enable_cooling_markers = true;
                // Disable motion planner when traveling to first object point.
                m_avoid_crossing_perimeters.disable_once();
                // Ff we are printing the bottom layer of an object, and we have already finished
                // another one, set first layer temperatures. This happens before the Z move
                // is triggered, so machine has more time to reach such temperatures.
                this->placeholder_parser().set("current_object_idx", int(finished_objects));
                std::string between_objects_gcode = this->placeholder_parser_process(
                    "between_objects_gcode", print.config().between_objects_gcode.value, initial_extruder_id);
                // Set first layer bed and extruder temperatures, don't wait for it to reach the temperature.
                this->_print_first_layer_bed_temperature(file, print, between_objects_gcode, initial_extruder_id,
                                                         false);
                this->_print_first_layer_extruder_temperatures(file, print, between_objects_gcode, initial_extruder_id,
                                                               false);
                file.writeln(between_objects_gcode);
            }
            // Reset the cooling buffer internal state (the current position, feed rate, accelerations).
            m_cooling_buffer->reset(this->writer().get_position());
            m_cooling_buffer->set_current_extruder(initial_extruder_id);
            // Process all layers of a single object instance (sequential mode) with a parallel pipeline:
            // Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
            // and export G-code into file.
            this->process_layers(print, tool_ordering, collect_layers_to_print(object),
                                 *print_object_instance_sequential_active - object.instances().data(),
                                 smooth_path_cache_global, file);
            ++finished_objects;
            // Flag indicating whether the nozzle temperature changes from 1st to 2nd layer were performed.
            // Reset it when starting another object from 1st layer.
            m_second_layer_things_done = false;
            prev_object = &object;
        }

        file.write(m_label_objects.maybe_stop_instance());
    }
    else
    {
        // Sort layers by Z.
        // All extrusion moves with the same top layer height are extruded uninterrupted.
        std::vector<std::pair<coordf_t, ObjectsLayerToPrint>> layers_to_print = collect_layers_to_print(print);
        pf_export.stage("  export: collect_layers_to_print");
        // Multi-Material wipe tower.
        if (has_wipe_tower && !layers_to_print.empty())
        {
            m_wipe_tower = std::make_unique<GCode::WipeTowerIntegration>(
                print.model().wipe_tower().position.cast<float>(), print.model().wipe_tower().rotation, print.config(),
                *print.wipe_tower_data().priming.get(), print.wipe_tower_data().tool_changes,
                *print.wipe_tower_data().final_purge.get());

            // Set position for wipe tower generation.
            Vec3d new_position = this->writer().get_position();
            new_position.z() = first_layer_height;
            this->writer().update_position(new_position);
            // The wipe tower sets the Z, so the first travel takes it as known.
            m_assumed_start_z.reset();

            if (print.config().single_extruder_multi_material_priming)
            {
                file.write(m_wipe_tower->prime(*this));
                // Verify, whether the print overaps the priming extrusions.
                BoundingBoxf bbox_print(get_print_extrusions_extents(print));
                coordf_t twolayers_printz =
                    ((layers_to_print.size() == 1) ? layers_to_print.front() : layers_to_print[1]).first + EPSILON;
                for (const PrintObject *print_object : print.objects())
                    bbox_print.merge(get_print_object_extrusions_extents(*print_object, twolayers_printz));
                bbox_print.merge(get_wipe_tower_extrusions_extents(print, twolayers_printz));
                BoundingBoxf bbox_prime(get_wipe_tower_priming_extrusions_extents(print));
                bbox_prime.offset(0.5f);
                bool overlap = bbox_prime.overlap(bbox_print);

                if (print.config().gcode_flavor == gcfMarlinLegacy || print.config().gcode_flavor == gcfMarlinFirmware)
                {
                    file.write(this->retract_and_wipe());
                    file.write("M300 S800 P500\n"); // Beep for 500ms, tone 800Hz.
                    if (overlap)
                    {
                        // Wait for the user to remove the priming extrusions.
                        file.write("M1 Remove priming towers and click button.\n");
                    }
                    else
                    {
                        // Just wait for a bit to let the user check, that the priming succeeded.
                        file.write("M1 S10\n");
                    }
                }
                else
                {
                    // This is not Marlin, M1 command is probably not supported.
                    // (Issue with prime tower on rafts)
                    if (overlap)
                    {
                        print.active_step_add_warning(PrintStateBase::WarningLevel::CRITICAL,
                                                      _u8L("Your print is very close to the priming regions. "
                                                           "Make sure there is no collision."));
                    }
                    else
                    {
                        // Just continue printing, no action necessary.
                    }
                }

                // When priming is enabled, extruders are ordered (inside ToolOrdering::collect_extruder_statistics())
                // in such a way that the last one is the first printing extruder (actually printing, not just priming).
                const unsigned int first_printing_extruder_after_priming = tool_ordering.all_extruders().back();

                // Because CoolingBuffer doesn't process the priming of extruders, set the current extruder
                // to the actual first printing extruder (that is also the last primed extruder).
                m_cooling_buffer->set_current_extruder(first_printing_extruder_after_priming);
                if (m_pressure_equalizer)
                    m_pressure_equalizer->set_current_extruder(first_printing_extruder_after_priming);
            }
            print.throw_if_canceled();
        }
        // Process all layers of all objects (non-sequential mode) with a parallel pipeline:
        // Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
        // and export G-code into file.
        this->process_layers(print, tool_ordering, print_object_instances_ordering, layers_to_print,
                             smooth_path_cache_global, file);
        file.write(m_label_objects.maybe_stop_instance());
        if (m_wipe_tower)
            // Purge the extruder, pull out the active filament.
            file.write(m_wipe_tower->finalize(*this));
    }
    pf_export.stage("  export: process_layers (pipeline)");

    // Counts the colour changes still waiting: no extrusion followed them, so they were never written
    if (!m_held_color_changes.empty())
    {
        DBG_COUNT_ADD("COLOR_CHANGE_HELD_LATE", m_held_color_changes.size());
        m_held_color_changes.clear();
    }

    // The test's value ends with its last layer, so the print's last retraction is the configuration's
    if (m_calibration_state)
    {
        file.write(m_calibration_state->end());
        if (Extruder *extruder = m_writer.extruder(); extruder != nullptr)
        {
            extruder->set_retract_length(std::nullopt);
            extruder->set_retract_speed(std::nullopt);
        }
    }

    // Write end commands to file.
    file.write(this->retract_and_wipe());
    file.write(m_writer.set_fan(0));
    // The schedule ends before the end G-code, so that G-code is written as typed
    if (m_calibration_schedule)
        file.write(m_calibration_schedule->end());

    // adds tag for processor
    file.write_format(";%s%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role).c_str(),
                      gcode_extrusion_role_to_string(GCodeExtrusionRole::Custom).c_str());

    // Process filament-specific gcode in extruder order.
    {
        DynamicConfig config;
        config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
        config.set_key_value("layer_z", new ConfigOptionFloat(m_writer.get_position().z() - this->total_z_offset()));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        if (print.config().single_extruder_multi_material)
        {
            // Process the end_filament_gcode for the active filament only.
            int extruder_id = m_writer.extruder()->id();
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(extruder_id));
            file.writeln(this->placeholder_parser_process("end_filament_gcode",
                                                          print.config().end_filament_gcode.get_at(extruder_id),
                                                          extruder_id, &config));
        }
        else
        {
            for (const std::string &end_gcode : print.config().end_filament_gcode.values)
            {
                int extruder_id = (unsigned int) (&end_gcode - &print.config().end_filament_gcode.values.front());
                config.set_key_value("filament_extruder_id", new ConfigOptionInt(extruder_id));
                file.writeln(this->placeholder_parser_process("end_filament_gcode", end_gcode, extruder_id, &config));
            }
        }
        file.writeln(this->placeholder_parser_process("end_gcode", print.config().end_gcode, m_writer.extruder()->id(),
                                                      &config));
    }
    file.write(m_writer.update_progress(m_layer_count, m_layer_count, true)); // 100%
    file.write(m_writer.postamble());

    // From now to the end of G-code, the G-code find / replace post-processor will be disabled.
    // Thus the preFlight generated config will NOT be processed by the G-code post-processor.
    file.find_replace_supress();

    // adds tags for time estimators
    if (print.config().remaining_times.value)
        file.write_format(";%s\n",
                          GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Last_Line_M73_Placeholder).c_str());

    print.throw_if_canceled();

    // Get filament stats.
    const std::string filament_stats_string_out = DoExport::update_print_stats_and_format_filament_stats(
        // Const inputs
        has_wipe_tower, print.wipe_tower_data(), this->config(), m_writer.extruders(), initial_extruder_id,
        tool_ordering.toolchanges_count(),
        // Modifies
        print.print_statistics(), export_to_binary_gcode, m_processor.get_binary_data());

    if (!export_to_binary_gcode)
    {
        // Job statistics
        file.write_format("; layer_count = %u\n", m_layer_count);
        file.writeln("; print_height = " + float_to_string_decimal_point(m_max_layer_z));

        file.write_format("; objects_info = %s\n", m_label_objects.all_objects_header_singleline_json().c_str());
        file.write(filament_stats_string_out);
    }

    if (export_to_binary_gcode)
    {
        bgcode::binarize::BinaryData &binary_data = m_processor.get_binary_data();
        if (print.print_statistics().total_toolchanges > 0)
            binary_data.print_metadata.raw_data.emplace_back("total toolchanges",
                                                             std::to_string(
                                                                 print.print_statistics().total_toolchanges));
        char buf[1024];
        sprintf(buf, "%.2lf", m_max_layer_z);
        binary_data.printer_metadata.raw_data.emplace_back("max_layer_z", buf);

        // Now the objects info.
        binary_data.printer_metadata.raw_data.emplace_back("objects_info",
                                                           m_label_objects.all_objects_header_singleline_json());
    }
    else
    {
        // if exporting gcode in ascii format, statistics export is done here
        file.write("\n");
        file.write_format(PrintStatistics::TotalFilamentUsedGValueMask.c_str(), print.print_statistics().total_weight);
        file.write_format(PrintStatistics::TotalFilamentCostValueMask.c_str(), print.print_statistics().total_cost);
        file.write_format(PrintStatistics::TotalFilamentUsedWipeTowerValueMask.c_str(),
                          print.print_statistics().total_wipe_tower_filament_weight);
        if (print.print_statistics().total_toolchanges > 0)
            file.write_format("; total toolchanges = %i\n", print.print_statistics().total_toolchanges);
        file.write_format(
            ";%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Estimated_Printing_Time_Placeholder).c_str());

        // if exporting gcode in ascii format, config export is done here
        // Append full config, delimited by two 'phony' configuration keys preflight_config = begin and preflight_config = end.
        // The delimiters are structured as configuration key / value pairs to be parsable by G-code viewers.
        {
            file.write("\n; preflight_config = begin\n");
            std::string full_config;
            append_full_config(*m_print, full_config);
            if (!full_config.empty())
                file.write(full_config);
            file.write("; preflight_config = end\n");
        }

        if (std::optional<std::string> line_M84 = find_M84(print.config().end_gcode);
            is_mk2_or_mk3(print.config().printer_model) && line_M84.has_value())
        {
            file.writeln(*line_M84);
        }
    }
    pf_export.stage("  export: end gcode + config + stats");
    print.throw_if_canceled();
}

// Fill in cache of smooth paths for perimeters, fills and supports of the given object layers.
// Based on params, the paths are either decimated to sparser polylines, or interpolated with circular arches.
void GCodeGenerator::smooth_path_interpolate(const ObjectLayerToPrint &object_layer_to_print,
                                             const PrintConfig &print_config, GCode::SmoothPathCache &out)
{
    const PrintObject *object = object_layer_to_print.object();
    if (object == nullptr)
        return;
    const GCode::SmoothPathCache::InterpolationParameters params = interpolation_parameters(print_config,
                                                                                            object->config());
    if (const Layer *layer = object_layer_to_print.object_layer; layer)
    {
        for (const LayerRegion *layerm : layer->regions())
        {
            out.interpolate_add(layerm->perimeters(), params);
            out.interpolate_add(layerm->fills(), params);
        }
    }
    if (const SupportLayer *layer = object_layer_to_print.support_layer; layer)
        out.interpolate_add(layer->support_fills, params);
}

// The serial generator stage of the export pipeline queries the layers' role indexes
// (interlocking flow, over-bridge speed) and would build each one on first use, one layer
// at a time; build them in parallel first. A print whose regions cannot query them pays
// nothing.
void GCodeGenerator::prebuild_role_indexes(const Print &print)
{
    bool queried = false;
    for (const PrintObject *object : print.objects())
        for (const PrintRegion &region : object->all_regions())
            if (region.config().interlock_perimeters_enabled.value || region.config().over_bridge_speed.value > 0)
                queried = true;
    if (!queried)
        return;
    for (const PrintObject *object : print.objects())
    {
        const auto layers = object->layers();
        tbb::parallel_for(tbb::blocked_range<size_t>(0, layers.size()),
                          [&layers, &print](const tbb::blocked_range<size_t> &range)
                          {
                              for (size_t i = range.begin(); i < range.end(); ++i)
                              {
                                  print.throw_if_canceled();
                                  layers[i]->role_index();
                              }
                          });
    }
}

// Process all layers of all objects (non-sequential mode) with a parallel pipeline:
// Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
// and export G-code into file.
void GCodeGenerator::process_layers(const Print &print, const ToolOrdering &tool_ordering,
                                    const std::vector<const PrintInstance *> &print_object_instances_ordering,
                                    const std::vector<std::pair<coordf_t, ObjectsLayerToPrint>> &layers_to_print,
                                    const GCode::SmoothPathCache &smooth_path_cache_global,
                                    GCodeOutputStream &output_stream)
{
    PerfAccumTimer t_smooth, t_generator, t_spiral, t_equalizer, t_cooling, t_output;
    PerfAccumTimer t_set_status;
    // The layer progress takes ~17 distinct values; the status (a gettext lookup and a UI event)
    // is posted only when the percent changes.
    int last_progress = -1;
    const std::string progress_message = _u8L("Generating G-code layers");
    std::chrono::steady_clock::time_point pipeline_t0;
    if constexpr (PERF_TIMING)
        pipeline_t0 = std::chrono::steady_clock::now();
    auto elapsed = [&pipeline_t0]() -> double
    {
        if (PERF_TIMING)
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pipeline_t0).count();
        return 0.0;
    };

    size_t layer_to_print_idx = 0;
    const auto smooth_path_interpolator = tbb::make_filter<void, std::pair<size_t, GCode::SmoothPathCache>>(
        tbb_filtermode::serial_in_order,
        [this, &print, &layers_to_print, &layer_to_print_idx, &t_smooth, &t_set_status, &elapsed, &last_progress,
         &progress_message](tbb::flow_control &fc) -> std::pair<size_t, GCode::SmoothPathCache>
        {
            if (layer_to_print_idx >= layers_to_print.size())
            {
                if (layer_to_print_idx == layers_to_print.size() + (m_pressure_equalizer ? 1 : 0))
                {
                    fc.stop();
                    return {};
                }
                else
                {
                    return {layer_to_print_idx++, {}};
                }
            }
            else
            {
                print.throw_if_canceled();
                size_t idx = layer_to_print_idx++;
                if (PERF_TIMING)
                    if (idx < 5 || idx % 20 == 0 || idx == layers_to_print.size() - 1)
                        fprintf(stderr, "[TIMELINE] L%03zu smooth   ENTER  @ %7.1fms\n", idx, elapsed());
                if (layers_to_print.size() > 0)
                {
                    int progress = 33 + static_cast<int>(((idx + 1) * 17.0) / layers_to_print.size());
                    if (progress != last_progress)
                    {
                        last_progress = progress;
                        if (PERF_TIMING)
                        {
                            auto tss0 = std::chrono::steady_clock::now();
                            const_cast<Print &>(print).set_status(progress, progress_message);
                            t_set_status.add(tss0, std::chrono::steady_clock::now());
                        }
                        else
                        {
                            const_cast<Print &>(print).set_status(progress, progress_message);
                        }
                    }
                }
                auto ts0 = std::chrono::steady_clock::now();
                GCode::SmoothPathCache smooth_path_cache;
                for (const ObjectLayerToPrint &l : layers_to_print[idx].second)
                    GCodeGenerator::smooth_path_interpolate(l, print.config(), smooth_path_cache);
                t_smooth.add(ts0, std::chrono::steady_clock::now());
                if (PERF_TIMING)
                    if (idx < 5 || idx % 20 == 0 || idx == layers_to_print.size() - 1)
                        fprintf(stderr, "[TIMELINE] L%03zu smooth   EXIT   @ %7.1fms\n", idx, elapsed());
                return {idx, std::move(smooth_path_cache)};
            }
        });
    const auto generator = tbb::make_filter<std::pair<size_t, GCode::SmoothPathCache>, LayerResult>(
        tbb_filtermode::serial_in_order,
        [this, &print, &tool_ordering, &print_object_instances_ordering, &layers_to_print, &smooth_path_cache_global,
         &t_generator, &elapsed](std::pair<size_t, GCode::SmoothPathCache> in) -> LayerResult
        {
            size_t layer_to_print_idx = in.first;
            if (layer_to_print_idx == layers_to_print.size())
            {
                return LayerResult::make_nop_layer_result();
            }
            else
            {
                if (PERF_TIMING)
                    if (layer_to_print_idx < 5 || layer_to_print_idx % 20 == 0 ||
                        layer_to_print_idx == layers_to_print.size() - 1)
                        fprintf(stderr, "[TIMELINE] L%03zu generate ENTER  @ %7.1fms\n", layer_to_print_idx, elapsed());
                auto tg0 = std::chrono::steady_clock::now();
                const std::pair<coordf_t, ObjectsLayerToPrint> &layer = layers_to_print[layer_to_print_idx];
                const LayerTools &layer_tools = tool_ordering.tools_for_layer(layer.first);
                if (m_wipe_tower && layer_tools.has_wipe_tower)
                    m_wipe_tower->next_layer();
                print.throw_if_canceled();
                auto result = this->process_layer(print, layer.second, layer_tools,
                                                  GCode::SmoothPathCaches{smooth_path_cache_global, in.second},
                                                  &layer == &layers_to_print.back(), &print_object_instances_ordering,
                                                  size_t(-1));
                t_generator.add(tg0, std::chrono::steady_clock::now());
                if (PERF_TIMING)
                    if (layer_to_print_idx < 5 || layer_to_print_idx % 20 == 0 ||
                        layer_to_print_idx == layers_to_print.size() - 1)
                        fprintf(stderr, "[TIMELINE] L%03zu generate EXIT   @ %7.1fms\n", layer_to_print_idx, elapsed());
                return result;
            }
        });
    const auto spiral_vase = tbb::make_filter<LayerResult, LayerResult>(
        tbb_filtermode::serial_in_order,
        [spiral_vase = this->m_spiral_vase.get(), &layers_to_print, &t_spiral](LayerResult in) -> LayerResult
        {
            if (in.nop_layer_result)
                return in;
            auto ts0 = std::chrono::steady_clock::now();
            spiral_vase->enable(in.spiral_vase_enable);
            bool last_layer = in.layer_id == layers_to_print.size() - 1;
            LayerResult out{spiral_vase->process_layer(std::move(in.gcode), last_layer), in.layer_id,
                            in.spiral_vase_enable, in.cooling_buffer_flush};
            t_spiral.add(ts0, std::chrono::steady_clock::now());
            return out;
        });
    const auto pressure_equalizer = tbb::make_filter<LayerResult, LayerResult>(
        tbb_filtermode::serial_in_order,
        [pressure_equalizer = this->m_pressure_equalizer.get(), &t_equalizer](LayerResult in) -> LayerResult
        {
            auto te0 = std::chrono::steady_clock::now();
            LayerResult out = pressure_equalizer->process_layer(std::move(in));
            t_equalizer.add(te0, std::chrono::steady_clock::now());
            return out;
        });
    size_t cooling_layer_idx = 0;
    const auto cooling = tbb::make_filter<LayerResult, std::string>(
        tbb_filtermode::serial_in_order,
        [cooling_buffer = this->m_cooling_buffer.get(), &t_cooling, &elapsed, &cooling_layer_idx,
         &layers_to_print](LayerResult in) -> std::string
        {
            if (in.nop_layer_result)
                return in.gcode;
            size_t idx = cooling_layer_idx++;
            if (PERF_TIMING)
                if (idx < 5 || idx % 20 == 0 || idx == layers_to_print.size() - 1)
                    fprintf(stderr, "[TIMELINE] L%03zu cooling  ENTER  @ %7.1fms\n", idx, elapsed());
            auto tc0 = std::chrono::steady_clock::now();
            auto result = cooling_buffer->process_layer(std::move(in.gcode), in.layer_id, in.cooling_buffer_flush);
            t_cooling.add(tc0, std::chrono::steady_clock::now());
            if (PERF_TIMING)
                if (idx < 5 || idx % 20 == 0 || idx == layers_to_print.size() - 1)
                    fprintf(stderr, "[TIMELINE] L%03zu cooling  EXIT   @ %7.1fms\n", idx, elapsed());
            return result;
        });
    const auto find_replace = tbb::make_filter<std::string, std::string>(
        tbb_filtermode::serial_in_order, [find_replace = this->m_find_replace.get()](std::string s) -> std::string
        { return find_replace->process_layer(std::move(s)); });
    size_t output_layer_idx = 0;
    const auto output = tbb::make_filter<std::string, void>(
        tbb_filtermode::serial_in_order,
        [&output_stream, &t_output, &elapsed, &output_layer_idx, &layers_to_print](std::string s)
        {
            size_t idx = output_layer_idx++;
            if (PERF_TIMING)
                if (idx < 5 || idx % 20 == 0 || idx == layers_to_print.size() - 1)
                    fprintf(stderr, "[TIMELINE] L%03zu output   ENTER  @ %7.1fms\n", idx, elapsed());
            auto to0 = std::chrono::steady_clock::now();
            output_stream.write(s);
            t_output.add(to0, std::chrono::steady_clock::now());
            if (PERF_TIMING)
                if (idx < 5 || idx % 20 == 0 || idx == layers_to_print.size() - 1)
                    fprintf(stderr, "[TIMELINE] L%03zu output   EXIT   @ %7.1fms\n", idx, elapsed());
        });

    tbb::filter<void, LayerResult> pipeline_to_layerresult = smooth_path_interpolator & generator;
    if (m_spiral_vase)
        pipeline_to_layerresult = pipeline_to_layerresult & spiral_vase;
    if (m_pressure_equalizer)
        pipeline_to_layerresult = pipeline_to_layerresult & pressure_equalizer;

    tbb::filter<LayerResult, std::string> pipeline_to_string = cooling;
    if (m_find_replace)
        pipeline_to_string = pipeline_to_string & find_replace;

    TBBLocalesSetter locales_setter;
    output_stream.find_replace_supress();
    tbb::parallel_pipeline(12, pipeline_to_layerresult & pipeline_to_string & output);
    output_stream.find_replace_enable();

    perf_print("[TIMING]   gcode pipeline breakdown (%zu layers):\n"
               "[TIMING]     set_status:     %7.1fms\n"
               "[TIMING]     smooth_path:    %7.1fms\n"
               "[TIMING]     process_layer:  %7.1fms\n"
               "[TIMING]     spiral_vase:    %7.1fms\n"
               "[TIMING]     equalizer:      %7.1fms\n"
               "[TIMING]     cooling:        %7.1fms\n"
               "[TIMING]     output/write:   %7.1fms\n"
               "[TIMING]     process_buffer: %7.1fms (inside output_stream.write)\n",
               layers_to_print.size(), t_set_status.ms(), t_smooth.ms(), t_generator.ms(), t_spiral.ms(),
               t_equalizer.ms(), t_cooling.ms(), t_output.ms(), output_stream.process_buffer_ms());
}

// Process all layers of a single object instance (sequential mode) with a parallel pipeline:
// Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
// and export G-code into file.
void GCodeGenerator::process_layers(const Print &print, const ToolOrdering &tool_ordering,
                                    ObjectsLayerToPrint layers_to_print, const size_t single_object_idx,
                                    const GCode::SmoothPathCache &smooth_path_cache_global,
                                    GCodeOutputStream &output_stream)
{
    PerfAccumTimer t_output;

    size_t layer_to_print_idx = 0;
    const auto smooth_path_interpolator = tbb::make_filter<void, std::pair<size_t, GCode::SmoothPathCache>>(
        tbb_filtermode::serial_in_order,
        [this, &print, &layers_to_print,
         &layer_to_print_idx](tbb::flow_control &fc) -> std::pair<size_t, GCode::SmoothPathCache>
        {
            if (layer_to_print_idx >= layers_to_print.size())
            {
                if (layer_to_print_idx == layers_to_print.size() + (m_pressure_equalizer ? 1 : 0))
                {
                    fc.stop();
                    return {};
                }
                else
                {
                    // Pressure equalizer need insert empty input. Because it returns one layer back.
                    // Insert NOP (no operation) layer;
                    return {layer_to_print_idx++, {}};
                }
            }
            else
            {
                print.throw_if_canceled();
                size_t idx = layer_to_print_idx++;
                if (layers_to_print.size() > 0)
                {
                    // Progress from 33% to 50% (layer-by-layer GCode generation) = 17% range
                    // Use (idx+1) to ensure last layer reaches 50%
                    int progress = 33 + static_cast<int>(((idx + 1) * 17.0) / layers_to_print.size());
                    const_cast<Print &>(print).set_status(progress, _u8L("Generating G-code layers"));
                }
                GCode::SmoothPathCache smooth_path_cache;
                GCodeGenerator::smooth_path_interpolate(layers_to_print[idx], print.config(), smooth_path_cache);
                return {idx, std::move(smooth_path_cache)};
            }
        });
    const auto generator = tbb::make_filter<std::pair<size_t, GCode::SmoothPathCache>, LayerResult>(
        tbb_filtermode::serial_in_order,
        [this, &print, &tool_ordering, &layers_to_print, &smooth_path_cache_global,
         single_object_idx](std::pair<size_t, GCode::SmoothPathCache> in) -> LayerResult
        {
            size_t layer_to_print_idx = in.first;
            if (layer_to_print_idx == layers_to_print.size())
            {
                // Pressure equalizer need insert empty input. Because it returns one layer back.
                // Insert NOP (no operation) layer;
                return LayerResult::make_nop_layer_result();
            }
            else
            {
                ObjectLayerToPrint &layer = layers_to_print[layer_to_print_idx];
                print.throw_if_canceled();
                return this->process_layer(print, {std::move(layer)}, tool_ordering.tools_for_layer(layer.print_z()),
                                           GCode::SmoothPathCaches{smooth_path_cache_global, in.second},
                                           &layer == &layers_to_print.back(), nullptr, single_object_idx);
            }
        });
    // The pipeline is variable: The vase mode filter is optional.
    const auto spiral_vase = tbb::make_filter<LayerResult, LayerResult>(
        tbb_filtermode::serial_in_order,
        [spiral_vase = this->m_spiral_vase.get(), &layers_to_print](LayerResult in) -> LayerResult
        {
            if (in.nop_layer_result)
                return in;
            spiral_vase->enable(in.spiral_vase_enable);
            bool last_layer = in.layer_id == layers_to_print.size() - 1;
            return {spiral_vase->process_layer(std::move(in.gcode), last_layer), in.layer_id, in.spiral_vase_enable,
                    in.cooling_buffer_flush};
        });
    const auto pressure_equalizer = tbb::make_filter<LayerResult, LayerResult>(
        tbb_filtermode::serial_in_order,
        [pressure_equalizer = this->m_pressure_equalizer.get()](LayerResult in) -> LayerResult
        { return pressure_equalizer->process_layer(std::move(in)); });
    const auto cooling = tbb::make_filter<LayerResult, std::string>(
        tbb_filtermode::serial_in_order,
        [cooling_buffer = this->m_cooling_buffer.get()](LayerResult in) -> std::string
        {
            if (in.nop_layer_result)
                return in.gcode;
            return cooling_buffer->process_layer(std::move(in.gcode), in.layer_id, in.cooling_buffer_flush);
        });
    const auto find_replace = tbb::make_filter<std::string, std::string>(
        tbb_filtermode::serial_in_order, [find_replace = this->m_find_replace.get()](std::string s) -> std::string
        { return find_replace->process_layer(std::move(s)); });
    const auto output = tbb::make_filter<std::string, void>(tbb_filtermode::serial_in_order,
                                                            [&output_stream, &t_output](std::string s)
                                                            {
                                                                auto to0 = std::chrono::steady_clock::now();
                                                                output_stream.write(s);
                                                                t_output.add(to0, std::chrono::steady_clock::now());
                                                            });

    tbb::filter<void, LayerResult> pipeline_to_layerresult = smooth_path_interpolator & generator;
    if (m_spiral_vase)
        pipeline_to_layerresult = pipeline_to_layerresult & spiral_vase;
    if (m_pressure_equalizer)
        pipeline_to_layerresult = pipeline_to_layerresult & pressure_equalizer;

    tbb::filter<LayerResult, std::string> pipeline_to_string = cooling;
    if (m_find_replace)
        pipeline_to_string = pipeline_to_string & find_replace;

    // It registers a handler that sets locales to "C" before any TBB thread starts participating in tbb::parallel_pipeline.
    // Handler is unregistered when the destructor is called.
    TBBLocalesSetter locales_setter;
    // The pipeline elements are joined using const references, thus no copying is performed.
    output_stream.find_replace_supress();
    tbb::parallel_pipeline(12, pipeline_to_layerresult & pipeline_to_string & output);
    output_stream.find_replace_enable();
}

std::string GCodeGenerator::placeholder_parser_process(const std::string &name, const std::string &templ,
                                                       unsigned int current_extruder_id,
                                                       const DynamicConfig *config_override)
{
#ifndef NDEBUG // CHECK_CUSTOM_GCODE_PLACEHOLDERS
    if (config_override)
    {
        const auto &custom_gcode_placeholders = custom_gcode_specific_placeholders();

        // 1-st check: custom G-code "name" have to be present in s_CustomGcodeSpecificOptions;
        //if (custom_gcode_placeholders.count(name) > 0) {
        //    const auto& placeholders = custom_gcode_placeholders.at(name);
        if (auto it = custom_gcode_placeholders.find(name); it != custom_gcode_placeholders.end())
        {
            const auto &placeholders = it->second;

            for (const std::string &key : config_override->keys())
            {
                // 2-nd check: "key" have to be present in s_CustomGcodeSpecificOptions for "name" custom G-code ;
                if (std::find(placeholders.begin(), placeholders.end(), key) == placeholders.end())
                    throw Luminary::PlaceholderParserError(format("\"%s\" placeholder for \"%s\" custom G-code \n"
                                                                  "needs to be added to s_CustomGcodeSpecificOptions",
                                                                  key.c_str(), name.c_str()));
                // 3-rd check: "key" have to be present in CustomGcodeSpecificConfigDef for "key" placeholder;
                if (!custom_gcode_specific_config_def.has(key))
                    throw Luminary::PlaceholderParserError(format("Definition of \"%s\" placeholder \n"
                                                                  "needs to be added to CustomGcodeSpecificConfigDef",
                                                                  key.c_str()));
            }
        }
        else
            throw Luminary::PlaceholderParserError(
                format("\"%s\" custom G-code needs to be added to s_CustomGcodeSpecificOptions", name.c_str()));
    }
#endif

    PlaceholderParserIntegration &ppi = m_placeholder_parser_integration;
    try
    {
        ppi.update_from_gcodewriter(m_writer, m_print->wipe_tower_data());
        std::string output = ppi.parser.process(templ, current_extruder_id, config_override, &ppi.output_config,
                                                &ppi.context);
        ppi.validate_output_vector_variables();

        if (const std::vector<double> &pos = ppi.opt_position->values; ppi.position != pos)
        {
            // Update G-code writer.
            m_writer.update_position({pos[0], pos[1], pos[2]});
            this->last_position = this->gcode_to_point({pos[0], pos[1]});
            // A position reported by custom G-code is known to the first travel.
            m_assumed_start_z.reset();
        }

        for (const Extruder &e : m_writer.extruders())
        {
            unsigned int eid = e.id();
            assert(eid < ppi.num_extruders);
            if (eid < ppi.num_extruders)
            {
                if (!m_writer.config.use_relative_e_distances &&
                    !is_approx(ppi.e_position[eid], ppi.opt_e_position->values[eid]))
                    const_cast<Extruder &>(e).set_position(ppi.opt_e_position->values[eid]);
                if (!is_approx(ppi.e_retracted[eid], ppi.opt_e_retracted->values[eid]) ||
                    !is_approx(ppi.e_restart_extra[eid], ppi.opt_e_restart_extra->values[eid]))
                    const_cast<Extruder &>(e).set_retracted(ppi.opt_e_retracted->values[eid],
                                                            ppi.opt_e_restart_extra->values[eid]);
            }
        }

        // While a calibration's bands print, the user's commands for the swept state are left out
        if (m_calibration_schedule)
            output = m_calibration_schedule->without_commands(std::move(output), name);
        return output;
    }
    catch (std::runtime_error &err)
    {
        // Collect the names of failed template substitutions for error reporting.
        auto it = ppi.failed_templates.find(name);
        if (it == ppi.failed_templates.end())
            // Only if there was no error reported for this template, store the first error message into the map to be reported.
            // We don't want to collect error message for each and every occurence of a single custom G-code section.
            ppi.failed_templates.insert(it, std::make_pair(name, std::string(err.what())));
        // Insert the macro error message into the G-code.
        return std::string("\n!!!!! Failed to process the custom G-code template ") + name + "\n" + err.what() +
               "!!!!! End of an error report for the custom G-code template " + name + "\n\n";
    }
}

// Parse the custom G-code, try to find mcode_set_temp_dont_wait and mcode_set_temp_and_wait or optionally G10 with temperature inside the custom G-code.
// Returns true if one of the temp commands are found, and try to parse the target temperature value into temp_out.
static bool custom_gcode_sets_temperature(const std::string &gcode, const int mcode_set_temp_dont_wait,
                                          const int mcode_set_temp_and_wait, const bool include_g10, int &temp_out)
{
    temp_out = -1;
    if (gcode.empty())
        return false;

    const char *ptr = gcode.data();
    bool temp_set_by_gcode = false;
    while (*ptr != 0)
    {
        // Skip whitespaces.
        for (; *ptr == ' ' || *ptr == '\t'; ++ptr)
            ;
        if (*ptr == 'M' || // Line starts with 'M'. It is a machine command.
            (*ptr == 'G' && include_g10))
        { // Only check for G10 if requested
            bool is_gcode = *ptr == 'G';
            ++ptr;
            // Parse the M or G code value.
            char *endptr = nullptr;
            int mgcode = int(strtol(ptr, &endptr, 10));
            if (endptr != nullptr && endptr != ptr && is_gcode ?
                                                               // G10 found
                    mgcode == 10
                                                               :
                                                               // M104/M109 or M140/M190 found.
                    (mgcode == mcode_set_temp_dont_wait || mgcode == mcode_set_temp_and_wait))
            {
                ptr = endptr;
                if (!is_gcode)
                    // Let the caller know that the custom M-code sets the temperature.
                    temp_set_by_gcode = true;
                // Now try to parse the temperature value.
                // While not at the end of the line:
                while (strchr(";\r\n\0", *ptr) == nullptr)
                {
                    // Skip whitespaces.
                    for (; *ptr == ' ' || *ptr == '\t'; ++ptr)
                        ;
                    if (*ptr == 'S')
                    {
                        // Skip whitespaces.
                        for (++ptr; *ptr == ' ' || *ptr == '\t'; ++ptr)
                            ;
                        // Parse an int.
                        endptr = nullptr;
                        long temp_parsed = strtol(ptr, &endptr, 10);
                        if (endptr > ptr)
                        {
                            ptr = endptr;
                            temp_out = temp_parsed;
                            // Let the caller know that the custom G-code sets the temperature
                            // Only do this after successfully parsing temperature since G10
                            // can be used for other reasons
                            temp_set_by_gcode = true;
                        }
                    }
                    else
                    {
                        // Skip this word.
                        for (; strchr(" \t;\r\n\0", *ptr) == nullptr; ++ptr)
                            ;
                    }
                }
            }
        }
        // Skip the rest of the line.
        for (; *ptr != 0 && *ptr != '\r' && *ptr != '\n'; ++ptr)
            ;
        // Skip the end of line indicators.
        for (; *ptr == '\r' || *ptr == '\n'; ++ptr)
            ;
    }
    return temp_set_by_gcode;
}

// Print the machine envelope G-code for Marlin firmware based on the "machine_max_xxx" parameters.
// Do not process this piece of G-code by the time estimator, it already knows the values through another sources.
void GCodeGenerator::print_machine_envelope(GCodeOutputStream &file, const Print &print)
{
    const GCodeFlavor flavor = print.config().gcode_flavor.value;
    const MachineLimitsUsage usage = print.config().machine_limits_usage.value;

    // The limits are written on a Marlin printer with Emit to G-code alone. The other firmwares keep their limits
    // in their own configuration (config.g, printer.cfg) or have none.
    if (!machine_limits_written(flavor, usage))
    {
        // Emit to G-code on a firmware that does not keep it is counted: no limit is written for it
        if (machine_limits_usage_for(flavor, usage) != usage)
            DBG_COUNT("MACHINE_LIMITS_EMIT_NOT_WRITTEN");
        return;
    }

    file.write_format("M201 X%d Y%d Z%d E%d ; sets maximum accelerations, mm/sec^2\n",
                      int(print.config().machine_max_acceleration_x.values.front() + 0.5),
                      int(print.config().machine_max_acceleration_y.values.front() + 0.5),
                      int(print.config().machine_max_acceleration_z.values.front() + 0.5),
                      int(print.config().machine_max_acceleration_e.values.front() + 0.5));
    file.write_format("M203 X%d Y%d Z%d E%d ; sets maximum feedrates, mm/sec\n",
                      int(print.config().machine_max_feedrate_x.values.front() + 0.5),
                      int(print.config().machine_max_feedrate_y.values.front() + 0.5),
                      int(print.config().machine_max_feedrate_z.values.front() + 0.5),
                      int(print.config().machine_max_feedrate_e.values.front() + 0.5));

    if (flavor == gcfMarlinLegacy)
        // Legacy Marlin uses M204 S[print] T[retract]
        file.write_format("M204 S%d T%d ; sets acceleration (S) and retract acceleration (T), mm/sec^2\n",
                          int(print.config().machine_max_acceleration_extruding.values.front() + 0.5),
                          int(print.config().machine_max_acceleration_retracting.values.front() + 0.5));
    else
        // New Marlin uses M204 P[print] R[retract] T[travel]
        file.write_format("M204 P%d R%d T%d ; sets acceleration (P, T) and retract acceleration (R), mm/sec^2\n",
                          int(print.config().machine_max_acceleration_extruding.values.front() + 0.5),
                          int(print.config().machine_max_acceleration_retracting.values.front() + 0.5),
                          int(print.config().machine_max_acceleration_travel.values.front() + 0.5));

    assert(is_decimal_separator_point());
    file.write_format("M205 X%.2lf Y%.2lf Z%.2lf E%.2lf ; sets the jerk limits, mm/sec\n",
                      print.config().machine_max_jerk_x.values.front(),
                      print.config().machine_max_jerk_y.values.front(),
                      print.config().machine_max_jerk_z.values.front(),
                      print.config().machine_max_jerk_e.values.front());
    file.write_format("M205 S%d T%d ; sets the minimum extruding and travel feed rate, mm/sec\n",
                      int(print.config().machine_min_extruding_rate.values.front() + 0.5),
                      int(print.config().machine_min_travel_rate.values.front() + 0.5));
}

std::string GCodeGenerator::_process_start_gcode(const Print &print, unsigned int current_extruder_id)
{
    const int num_extruders = print.config().nozzle_diameter.values.size();
    const int bed_temperature_extruder = print.config().bed_temperature_extruder;
    if (0 < bed_temperature_extruder && bed_temperature_extruder <= num_extruders)
    {
        const int first_layer_bed_temperature = print.config().first_layer_bed_temperature.get_at(
            bed_temperature_extruder - 1);
        DynamicConfig config;
        config.set_key_value("first_layer_bed_temperature",
                             new ConfigOptionInts(num_extruders, first_layer_bed_temperature));
        return this->placeholder_parser_process("start_gcode", print.config().start_gcode.value, current_extruder_id,
                                                &config);
    }
    else
    {
        return this->placeholder_parser_process("start_gcode", print.config().start_gcode.value, current_extruder_id);
    }
}

// Write 1st layer bed temperatures into the G-code.
// Only do that if the start G-code does not already contain any M-code controlling an extruder temperature.
// M140 - Set Extruder Temperature
// M190 - Set Extruder Temperature and Wait
void GCodeGenerator::_print_first_layer_bed_temperature(GCodeOutputStream &file, const Print &print,
                                                        const std::string &gcode,
                                                        unsigned int first_printing_extruder_id, bool wait)
{
    const bool autoemit = print.config().autoemit_temperature_commands;
    const int num_extruders = print.config().nozzle_diameter.values.size();
    const int bed_temperature_extruder = print.config().bed_temperature_extruder;
    const bool use_first_printing_extruder = bed_temperature_extruder <= 0 || bed_temperature_extruder > num_extruders;

    // Initial bed temperature based on the first printing extruder or based on the extruded in bed_temperature_extruder.
    int temp = print.config().first_layer_bed_temperature.get_at(
        use_first_printing_extruder ? first_printing_extruder_id : bed_temperature_extruder - 1);

    // Is the bed temperature set by the provided custom G-code?
    int temp_by_gcode = -1;
    bool temp_set_by_gcode = custom_gcode_sets_temperature(gcode, 140, 190, false, temp_by_gcode);
    if (autoemit && temp_set_by_gcode && temp_by_gcode >= 0 && temp_by_gcode < 1000)
        temp = temp_by_gcode;
    // Always call m_writer.set_bed_temperature() so it will set the internal "current" state of the bed temp as if
    // the custom start G-code emited these.
    std::string set_temp_gcode = m_writer.set_bed_temperature(temp, wait);
    if (autoemit && !temp_set_by_gcode)
        file.write(set_temp_gcode);
}

// Write chamber temperatures into the G-code.
// Only do that if the start G-code does not already contain any M-code controlling chamber temperature.
// M141 - Set chamber Temperature
// M191 - Set chamber Temperature and Wait
void GCodeGenerator::_print_first_layer_chamber_temperature(GCodeOutputStream &file, const Print &print,
                                                            const std::string &gcode, int temp, bool wait,
                                                            bool accurate)
{
    if (temp == 0)
        return;
    bool autoemit = print.config().autoemit_temperature_commands;
    // Is the bed temperature set by the provided custom G-code?
    int temp_by_gcode = -1;
    bool temp_set_by_gcode = custom_gcode_sets_temperature(gcode, 141, 191, false, temp_by_gcode);
    if (autoemit && temp_set_by_gcode && temp_by_gcode >= 0 && temp_by_gcode < 1000)
        temp = temp_by_gcode;
    // Always call m_writer.set_bed_temperature() so it will set the internal "current" state of the bed temp as if
    // the custom start G-code emited these.
    std::string set_temp_gcode = m_writer.set_chamber_temperature(temp, wait, accurate);
    if (autoemit && !temp_set_by_gcode)
        file.write(set_temp_gcode);
}

// Write 1st layer extruder temperatures into the G-code.
// Only do that if the start G-code does not already contain any M-code controlling an extruder temperature.
// M104 - Set Extruder Temperature
// M109 - Set Extruder Temperature and Wait
// RepRapFirmware: G10 Sxx
void GCodeGenerator::_print_first_layer_extruder_temperatures(GCodeOutputStream &file, const Print &print,
                                                              const std::string &gcode,
                                                              unsigned int first_printing_extruder_id, bool wait)
{
    bool autoemit = print.config().autoemit_temperature_commands;
    // Is the bed temperature set by the provided custom G-code?
    int temp_by_gcode = -1;
    bool include_g10 = (print.config().gcode_flavor == gcfRepRapFirmware || print.config().gcode_flavor == gcfRapid);
    if (!autoemit || custom_gcode_sets_temperature(gcode, 104, 109, include_g10, temp_by_gcode))
    {
        // Set the extruder temperature at m_writer, but throw away the generated G-code as it will be written with the custom G-code.
        int temp = print.config().first_layer_temperature.get_at(first_printing_extruder_id);
        if (autoemit && temp_by_gcode >= 0 && temp_by_gcode < 1000)
            temp = temp_by_gcode;
        m_writer.set_temperature(temp, wait, first_printing_extruder_id);
    }
    else
    {
        // Custom G-code does not set the extruder temperature. Do it now.
        if (print.config().single_extruder_multi_material.value)
        {
            // Set temperature of the first printing extruder only.
            int temp = print.config().first_layer_temperature.get_at(first_printing_extruder_id);
            if (temp > 0)
                file.write(m_writer.set_temperature(temp, wait, first_printing_extruder_id));
        }
        else
        {
            // Set temperatures of all the printing extruders.
            for (unsigned int tool_id : print.extruders())
            {
                int temp = print.config().first_layer_temperature.get_at(tool_id);

                if (print.config().ooze_prevention.value && tool_id != first_printing_extruder_id)
                {
                    const int first_layer_temp = temp;
                    if (print.config().idle_temperature.is_nil(tool_id))
                        temp += print.config().standby_temperature_delta.value;
                    else
                        temp = print.config().idle_temperature.get_at(tool_id);
                    // A first layer temperature of 0 leaves the tool to the user, and a standby value of 0 or
                    // less is no temperature, so no standby command is written for a tool ooze prevention cools.
                    if (ooze_prevention_cools_tool(print.config().idle_temperature,
                                                   print.config().standby_temperature_delta.value, tool_id) &&
                        (first_layer_temp <= 0 || temp <= 0))
                    {
                        DBG_COUNT("OOZE_COOLDOWN_SKIPPED_NO_TEMPERATURE");
                        continue;
                    }
                }

                if (temp > 0)
                    file.write(m_writer.set_temperature(temp, wait, tool_id));
            }
        }
    }
}

std::vector<GCode::InstanceToPrint> GCodeGenerator::sort_print_object_instances(
    const std::vector<ObjectLayerToPrint> &object_layers,
    // Ordering must be defined for normal (non-sequential print).
    const std::vector<const PrintInstance *> *ordering,
    // For sequential print, the instance of the object to be printing has to be defined.
    const size_t single_object_instance_idx)
{
    std::vector<InstanceToPrint> out;

    if (ordering == nullptr)
    {
        // Sequential print, single object is being printed.
        assert(object_layers.size() == 1);
        out.emplace_back(0, *object_layers.front().object(), single_object_instance_idx);
    }
    else
    {
        // Create mapping from PrintObject* to ObjectLayerToPrint ID.
        std::vector<std::pair<const PrintObject *, size_t>> sorted;
        sorted.reserve(object_layers.size());
        for (const ObjectLayerToPrint &object : object_layers)
            if (const PrintObject *print_object = object.object(); print_object)
                sorted.emplace_back(print_object, &object - object_layers.data());
        std::sort(sorted.begin(), sorted.end());

        if (!sorted.empty())
        {
            out.reserve(sorted.size());
            for (const PrintInstance *instance : *ordering)
            {
                const PrintObject &print_object = *instance->print_object;
                std::pair<const PrintObject *, size_t> key(&print_object, 0);
                auto it = std::lower_bound(sorted.begin(), sorted.end(), key);
                if (it != sorted.end() && it->first == &print_object)
                    // ObjectLayerToPrint for this PrintObject was found.
                    out.emplace_back(it->second, print_object, instance - print_object.instances().data());
            }
        }
    }
    return out;
}

namespace ProcessLayer
{

// current_extruder_id is the extruder loaded where the text is written
static std::string emit_custom_color_change_gcode_per_print_z(GCodeGenerator &gcodegen,
                                                              const CustomGCode::Item &custom_gcode,
                                                              unsigned int current_extruder_id,
                                                              const PrintConfig &config)
{
    const bool single_extruder_multi_material = config.single_extruder_multi_material;
    const bool single_extruder_printer = config.nozzle_diameter.size() == 1;
    const bool color_change = custom_gcode.type == CustomGCode::ColorChange;

    std::string gcode;

    int color_change_extruder = -1;
    if (color_change && custom_gcode.extruder > 0)
        color_change_extruder = single_extruder_printer ? 0 : custom_gcode.extruder - 1;

    if (color_change && color_change_extruder < 0)
    {
        // A colour change item without an extruder (malformed project data) has nothing to
        // emit; the tag would name extruder -1.
        DBG_COUNT("COLOR_CHANGE_EXTRUDER_INVALID");
        return gcode;
    }
    // Color Change or Tool Change as Color Change.
    // add tag for processor
    gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Color_Change) + ",T" +
             std::to_string(color_change_extruder) + "," + custom_gcode.color + "\n";

    DynamicConfig cfg;
    cfg.set_key_value("color_change_extruder", new ConfigOptionInt(color_change_extruder));
    if (single_extruder_multi_material && !single_extruder_printer && color_change_extruder >= 0 &&
        current_extruder_id != unsigned(color_change_extruder))
    {
        // On a single extruder multi material printer a colour change for a filament that is not loaded
        // where the text is written becomes a pause, so the user can swap that filament.
        gcode += gcodegen.placeholder_parser_process("pause_print_gcode", config.pause_print_gcode, current_extruder_id,
                                                     &cfg);
        gcode += "\n";
        gcode += "M117 Change filament for Extruder " + std::to_string(color_change_extruder) + "\n";
    }
    else
    {
        // A firmware colour change returns with the extruder primed. The writer is marked primed before
        // the script runs, so the script reads no retraction and what it reports stands.
        gcodegen.writer().extruder()->mark_primed();
        gcode += gcodegen.placeholder_parser_process("color_change_gcode", config.color_change_gcode,
                                                     current_extruder_id, &cfg);
        gcode += "\n";
    }

    return gcode;
}

static std::string emit_custom_gcode_per_print_z(GCodeGenerator &gcodegen, const CustomGCode::Item &custom_gcode,
                                                 unsigned int current_extruder_id, const PrintConfig &config)
{
    std::string gcode;

    // Extruder switches are processed by LayerTools, they should be filtered out.
    assert(custom_gcode.type != CustomGCode::ToolChange);

    CustomGCode::Type gcode_type = custom_gcode.type;
    const bool color_change = gcode_type == CustomGCode::ColorChange;
    const bool tool_change = gcode_type == CustomGCode::ToolChange;
    // Tool Change is applied as Color Change for a single extruder printer only.
    assert(!tool_change || config.nozzle_diameter.size() == 1);

    // we should add or not colorprint_change in respect to nozzle_diameter count instead of really used extruders count
    if (color_change || tool_change)
    {
        gcode += emit_custom_color_change_gcode_per_print_z(gcodegen, custom_gcode, current_extruder_id, config);
    }
    else
    {
        if (gcode_type == CustomGCode::PausePrint)
        { // Pause print
            const std::string pause_print_msg = custom_gcode.extra;

            // add tag for processor
            gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Pause_Print) + "\n";
            if (!pause_print_msg.empty())
            {
                // The message is one G-code line; a line break in it would be executed as G-code.
                std::string message_line = pause_print_msg;
                std::replace_if(
                    message_line.begin(), message_line.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');
                gcode += "M117 " + message_line + "\n";
            }

            DynamicConfig cfg;
            cfg.set_key_value("color_change_extruder", new ConfigOptionInt(int(current_extruder_id)));
            gcode += gcodegen.placeholder_parser_process("pause_print_gcode", config.pause_print_gcode,
                                                         current_extruder_id, &cfg);
        }
        else
        {
            // add tag for processor
            gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Custom_Code) + "\n";
            if (gcode_type == CustomGCode::Template) // Template Custom Gcode
                gcode += gcodegen.placeholder_parser_process("template_custom_gcode", config.template_custom_gcode,
                                                             current_extruder_id);
            else // custom Gcode
                gcode += custom_gcode.extra;
        }
        gcode += "\n";
    }

    return gcode;
}
} // namespace ProcessLayer

namespace Skirt
{
static void skirt_loops_per_extruder_all_printing(
    const Print &print, const LayerTools &layer_tools,
    std::map<unsigned int, std::pair<size_t, size_t>> &skirt_loops_per_extruder_out)
{
    // Prime all extruders printing over the 1st layer over the skirt lines.
    size_t n_loops = print.skirt().entities.size();
    size_t n_tools = layer_tools.extruders.size();
    size_t lines_per_extruder = (n_loops + n_tools - 1) / n_tools;
    for (size_t i = 0; i < n_loops; i += lines_per_extruder)
        skirt_loops_per_extruder_out[layer_tools.extruders[i / lines_per_extruder]] =
            std::pair<size_t, size_t>(i, std::min(i + lines_per_extruder, n_loops));
}

static std::map<unsigned int, std::pair<size_t, size_t>> make_skirt_loops_per_extruder_1st_layer(
    const Print &print, const LayerTools &layer_tools,
    // Heights (print_z) at which the skirt has already been extruded.
    std::vector<coordf_t> &skirt_done)
{
    // Extrude skirt at the print_z of the raft layers and normal object layers
    // not at the print_z of the interlaced support material layers.
    std::map<unsigned int, std::pair<size_t, size_t>> skirt_loops_per_extruder_out;
    //For sequential print, the following test may fail when extruding the 2nd and other objects.
    // assert(skirt_done.empty());
    if (skirt_done.empty() && print.has_skirt() && !print.skirt().entities.empty() && layer_tools.has_skirt)
    {
        skirt_loops_per_extruder_all_printing(print, layer_tools, skirt_loops_per_extruder_out);
        skirt_done.emplace_back(layer_tools.print_z);
    }
    return skirt_loops_per_extruder_out;
}

static std::map<unsigned int, std::pair<size_t, size_t>> make_skirt_loops_per_extruder_other_layers(
    const Print &print, const LayerTools &layer_tools,
    // Heights (print_z) at which the skirt has already been extruded.
    std::vector<coordf_t> &skirt_done)
{
    // Extrude skirt at the print_z of the raft layers and normal object layers
    // not at the print_z of the interlaced support material layers.
    std::map<unsigned int, std::pair<size_t, size_t>> skirt_loops_per_extruder_out;
    if (print.has_skirt() && !print.skirt().entities.empty() && layer_tools.has_skirt &&
        // Not enough skirt layers printed yet.
        // Skirt heights are recorded once for the whole print, so in a sequential print the skirt rises
        // with the first object and resumes only when a later object prints above it.
        (skirt_done.size() < (size_t) print.config().skirt_height.value || print.has_infinite_skirt()))
    {
        bool valid = !skirt_done.empty() && skirt_done.back() < layer_tools.print_z - EPSILON;
        assert(valid);
        // This print_z has not been extruded yet (sequential print)
        // Guard against an empty skirt_done: the skirt for this print_z may not have been emitted
        // yet, and skirt_done.back() is read below.
        if (valid)
        {
            // Prime all extruders planned for this layer, see
            // Tool change detection fix
            skirt_loops_per_extruder_all_printing(print, layer_tools, skirt_loops_per_extruder_out);
            assert(!skirt_done.empty());
            skirt_done.emplace_back(layer_tools.print_z);
        }
    }
    return skirt_loops_per_extruder_out;
}

} // namespace Skirt

bool GCodeGenerator::line_distancer_is_required(const std::vector<unsigned int> &extruder_ids)
{
    for (const unsigned id : extruder_ids)
    {
        const double travel_slope{this->m_config.travel_slope.get_at(id)};
        if (this->m_config.travel_lift_before_obstacle.get_at(id) && this->m_config.travel_max_lift.get_at(id) > 0 &&
            travel_slope > 0 && travel_slope < 90)
        {
            return true;
        }
    }
    return false;
}

Polyline GCodeGenerator::get_layer_change_xy_path(const Vec3d &from, const Vec3d &to)
{
    bool could_be_wipe_disabled{false};
    const bool needs_retraction{true};

    const Point start_point{this->gcode_to_point(from.head<2>())};
    const Point end_point{this->gcode_to_point(to.head<2>())};

    Polyline xy_path{this->generate_travel_xy_path(start_point, end_point, needs_retraction, could_be_wipe_disabled)};
    std::vector<Vec2d> gcode_xy_path;
    gcode_xy_path.reserve(xy_path.size());
    for (const Point &point : xy_path.points)
    {
        gcode_xy_path.push_back(this->point_to_gcode(point));
    }

    Polyline result;
    for (const Vec2d &point : gcode_xy_path)
    {
        result.points.push_back(gcode_to_point(point));
    }

    return result;
}

GCode::Impl::Travels::ElevatedTravelParams get_ramping_layer_change_params(
    const Vec3d &from, const Vec3d &to, const Polyline &xy_path, const FullPrintConfig &config,
    const unsigned extruder_id, const GCode::TravelObstacleTracker &obstacle_tracker)
{
    using namespace GCode::Impl::Travels;

    ElevatedTravelParams elevation_params{get_elevated_traval_params(xy_path, config, extruder_id, obstacle_tracker)};

    const double z_change = to.z() - from.z();
    elevation_params.lift_height = std::max(z_change, elevation_params.lift_height);

    const double path_length = unscaled(xy_path.length());
    const double lift_at_travel_end = std::min(elevation_params.lift_height,
                                               elevation_params.lift_height / elevation_params.slope_end * path_length);
    if (lift_at_travel_end < z_change)
    {
        elevation_params.lift_height = z_change;
        elevation_params.slope_end = path_length;
    }

    return elevation_params;
}

std::string GCodeGenerator::get_ramping_layer_change_gcode(const Vec3d &from, const Vec3d &to,
                                                           const unsigned extruder_id)
{
    const Polyline xy_path{this->get_layer_change_xy_path(from, to)};

    const GCode::Impl::Travels::ElevatedTravelParams elevation_params{
        get_ramping_layer_change_params(from, to, xy_path, m_config, extruder_id, m_travel_obstacle_tracker)};
    return this->generate_ramping_layer_change_gcode(xy_path, from.z(), elevation_params);
}

std::string GCodeGenerator::generate_ramping_layer_change_gcode(
    const Polyline &xy_path, const double initial_elevation,
    const GCode::Impl::Travels::ElevatedTravelParams &elevation_params)
{
    using namespace GCode::Impl::Travels;

    const std::vector<double> ensure_points_at_distances = linspace(
        elevation_params.slope_end - elevation_params.blend_width / 2.0,
        elevation_params.slope_end + elevation_params.blend_width / 2.0, elevation_params.parabola_points_count);

    Points3 travel{generate_elevated_travel(xy_path.points, ensure_points_at_distances, initial_elevation,
                                            ElevatedTravelFormula{elevation_params})};

    std::string travel_gcode;
    for (const Vec3crd &point : travel)
    {
        const Vec3d gcode_point{this->point_to_gcode(point)};
        travel_gcode += this->m_writer.travel_to_xyz_force(gcode_point, "layer change");
    }
    return travel_gcode;
}

#ifndef NDEBUG
static inline bool validate_smooth_path(const GCode::SmoothPath &smooth_path, bool loop)
{
    assert(!smooth_path.empty());

    for (auto it = std::next(smooth_path.begin()); it != smooth_path.end(); ++it)
    {
        assert(it->path.size() >= 2);
        assert(std::prev(it)->path.back().point == it->path.front().point);
    }
    assert(!loop || smooth_path.front().path.front().point == smooth_path.back().path.back().point);
    return true;
}
#endif //NDEBUG

namespace GCode
{

std::pair<GCode::SmoothPath, std::size_t> split_with_seam(const ExtrusionLoop &loop,
                                                          const boost::variant<Point, Seams::Scarf::Scarf> &seam,
                                                          const bool flipped,
                                                          const GCode::SmoothPathCache &smooth_path_cache,
                                                          const double scaled_resolution,
                                                          const double seam_point_merge_distance_threshold)
{
    if (loop.paths.empty() || loop.paths.front().empty())
    {
        return {SmoothPath{}, 0};
    }
    const auto seam_point{boost::get<Point>(&seam)};
    const auto scarf{boost::get<Seams::Scarf::Scarf>(&seam)};

    if (seam_point != nullptr)
    {
        return {smooth_path_cache.resolve_or_fit_split_with_seam(loop, flipped, scaled_resolution, *seam_point,
                                                                 seam_point_merge_distance_threshold),
                0};
    }
    else if (scarf != nullptr && scarf->start_point == scarf->end_point && !scarf->entire_loop)
    {
        return {smooth_path_cache.resolve_or_fit_split_with_seam(loop, flipped, scaled_resolution, scarf->start_point,
                                                                 seam_point_merge_distance_threshold),
                0};
    }
    else if (scarf != nullptr)
    {
        ExtrusionPaths paths{loop.paths};
        const auto apply_smoothing{[&](tcb::span<const ExtrusionPath> paths)
                                   { return smooth_path_cache.resolve_or_fit(paths, false, scaled<double>(0.0015)); }};
        return Seams::Scarf::add_scarf_seam(std::move(paths), *scarf, apply_smoothing, flipped);
    }
    else
    {
        throw std::runtime_error{"Unknown seam type!"};
    }
}
} // namespace GCode

// Whether a loop is the outer wall's: any of its pieces is, so a loop whose first piece is of another
// role (a width-split or overhang piece) still reads as the outer wall
static bool is_external_wall_loop(const ExtrusionLoop &loop)
{
    return std::any_of(loop.paths.begin(), loop.paths.end(),
                       [](const ExtrusionPath &path) { return path.role().is_external_perimeter(); });
}

using GCode::ExtrusionOrder::InstancePoint;

struct SmoothPathGenerator
{
    const Seams::Placer &seam_placer;
    const GCode::SmoothPathCaches &smooth_path_caches;
    const PrintConfig &config;
    // The project's object config: the smooth paths are generated before each instance applies its
    // own config, so object-level keys are read from the layer's object here, and from this for
    // the paths that belong to no object (skirt, brim, support, tower).
    const PrintObjectConfig &default_object_config;
    bool enable_loop_clipping;
    // The layer is spiralized by the vase filter, which drops its layer-start travel.
    bool spiral_layer;

    GCode::ExtrusionOrder::PathSmoothingResult operator()(const Layer *layer, const PrintRegion *region,
                                                          const ExtrusionEntityReference &extrusion_reference,
                                                          const unsigned extruder_id,
                                                          std::optional<InstancePoint> &previous_position)
    {
        const ExtrusionEntity *extrusion_entity{&extrusion_reference.extrusion_entity()};
        const PrintObjectConfig &object_config = layer != nullptr ? layer->object()->config() : default_object_config;
        const double scaled_resolution = scaled<double>(object_config.gcode_resolution.value);

        GCode::SmoothPath result;
        std::size_t wipe_offset{0};

        if (auto loop = dynamic_cast<const ExtrusionLoop *>(extrusion_entity))
        {
            // Because the G-code export has 1um resolution, don't generate segments shorter
            // than 1.5 microns, thus empty path segments will not be produced by G-code export.
            const auto seam_point_merge_distance_threshold{scaled<double>(0.0015)};
            const GCode::SmoothPathCache &smooth_path_cache{
                loop->role().is_perimeter() ? smooth_path_caches.layer_local() : smooth_path_caches.global()};
            const Point previous_point{previous_position ? previous_position->local_point : Point::Zero()};

            if (!config.spiral_vase && loop->role().is_perimeter() && layer != nullptr && region != nullptr)
            {
                boost::variant<Point, Seams::Scarf::Scarf> seam{
                    this->seam_placer.place_seam(layer, region, *loop, extrusion_reference.flipped(), previous_point)};
                std::tie(result, wipe_offset) = split_with_seam(*loop, seam, extrusion_reference.flipped(),
                                                                smooth_path_cache, scaled_resolution,
                                                                seam_point_merge_distance_threshold);
            }
            else
            {
                // For non-perimeter loops (like concentric infill), find the nearest VERTEX
                // to the nozzle position, not the nearest point on the path.
                //
                // Why this matters:
                //   - A square has 4 corners (vertices)
                //   - Splitting at an arbitrary point (like 3 o'clock midpoint) creates a 5th point
                //   - Splitting at a vertex keeps 4 points - no artificial geometry
                //   - The nearest vertex to the nozzle gives optimal travel distance
                Point split_point = previous_point;
                if (spiral_layer && loop->role().is_perimeter())
                {
                    // A spiralized loop starts where the previous layer ended, at the projection of that
                    // position onto the loop. The spiral filter drops the travel to the start, so a start at
                    // the nearest vertex instead lays the wall between the two points twice on that layer,
                    // and when a vertex the seam sat on vanishes (a rib ends) the next vertex can be tens of
                    // millimetres away.
                }
                else
                {
                    TravelOptimization::LoopVertexLocation nearest_vertex =
                        TravelOptimization::find_nearest_vertex_in_loop(*loop, previous_point);
                    if (nearest_vertex.valid())
                    {
                        split_point = nearest_vertex.vertex;
                    }
                    else
                    {
                        DBG_COUNT("LOOP_ENTRY_NO_VERTEX"); // the loop is split at the nozzle's own position
                    }
                }

                result = smooth_path_cache.resolve_or_fit_split_with_seam(*loop, extrusion_reference.flipped(),
                                                                          scaled_resolution, split_point,
                                                                          seam_point_merge_distance_threshold);
            }

            // Clip the path to avoid the extruder to get exactly on the first point of the
            // loop; if polyline was shorter than the clipping distance we'd get a null
            // polyline, so we discard it in that case.
            // The object's own configuration decides the seam gap's precedence; a loop of no object has none.
            const ModelConfig *object_own = layer != nullptr ? &layer->object()->model_object()->config : nullptr;
            if (const double extrusion_clipping = seam_gap_distance_value(config, object_own, default_object_config,
                                                                          extruder_id, is_external_wall_loop(*loop));
                enable_loop_clipping && extrusion_clipping > 0.)
            {
                clip_end(result, scaled<double>(extrusion_clipping),
                         scaled<double>(GCode::ExtrusionOrder::min_gcode_segment_length));
            }
            else if (enable_loop_clipping && extrusion_clipping < 0.)
            {
                // Extend the extrusion slightly after the seam.
                const double smooth_path_extension_length = -1. * scaled<double>(extrusion_clipping);
                const double smooth_path_extension_cut_length = length(result) - smooth_path_extension_length;
                GCode::SmoothPath smooth_path_extension = result;

                clip_end(smooth_path_extension, smooth_path_extension_cut_length,
                         scaled<double>(GCode::ExtrusionOrder::min_gcode_segment_length));
                Luminary::append(result, smooth_path_extension);
            }

            assert(validate_smooth_path(result, !enable_loop_clipping));
        }
        else if (auto multipath = dynamic_cast<const ExtrusionMultiPath *>(extrusion_entity))
        {
            result = smooth_path_caches.layer_local().resolve_or_fit(*multipath, extrusion_reference.flipped(),
                                                                     scaled_resolution);
        }
        else if (auto path = dynamic_cast<const ExtrusionPath *>(extrusion_entity))
        {
            result = GCode::SmoothPath{
                GCode::SmoothPathElement{path->attributes(),
                                         smooth_path_caches.layer_local().resolve_or_fit(*path,
                                                                                         extrusion_reference.flipped(),
                                                                                         scaled_resolution)}};
        }
        for (auto it{result.rbegin()}; it != result.rend(); ++it)
        {
            if (!it->path.empty())
            {
                previous_position = InstancePoint{it->path.back().point};
                break;
            }
        }

        return {result, wipe_offset};
    }
};

std::vector<GCode::ExtrusionOrder::ExtruderExtrusions> GCodeGenerator::get_sorted_extrusions(
    const Print &print, const ObjectsLayerToPrint &layers, const LayerTools &layer_tools,
    const std::vector<InstanceToPrint> &instances_to_print, const GCode::SmoothPathCaches &smooth_path_caches,
    const bool first_layer)
{
    // Map from extruder ID to <begin, end> index of skirt loops to be extruded with that extruder.
    // Extrude skirt at the print_z of the raft layers and normal object layers
    // not at the print_z of the interlaced support material layers.
    std::map<unsigned int, std::pair<size_t, size_t>> skirt_loops_per_extruder{
        first_layer ? Skirt::make_skirt_loops_per_extruder_1st_layer(print, layer_tools, m_skirt_done)
                    : Skirt::make_skirt_loops_per_extruder_other_layers(print, layer_tools, m_skirt_done)};

    const SmoothPathGenerator smooth_path{
        m_seam_placer,          smooth_path_caches, m_config, print.default_object_config(),
        m_enable_loop_clipping, m_spiral_layer};

    using GCode::ExtrusionOrder::ExtruderExtrusions;
    using GCode::ExtrusionOrder::get_extrusions;

    const std::optional<Point> previous_position{
        this->last_position ? std::optional{scaled(this->point_to_gcode(*this->last_position))} : std::nullopt};
    std::vector<ExtruderExtrusions> extrusions{get_extrusions(print, this->m_wipe_tower.get(), layers, first_layer,
                                                              layer_tools, instances_to_print, skirt_loops_per_extruder,
                                                              this->m_writer.extruder()->id(), smooth_path,
                                                              !this->m_brim_done, previous_position)};
    this->m_brim_done = true;

    return extrusions;
}

// Fingerprint of one layer's extrusions in emission order: every smooth path element hashed from
// its smaller end with its role family, summed (`hash`, order-insensitive) and chained in
// emission order (`ord`). A layer whose `hash` holds while `ord` moves only reordered its paths;
// a moved seam or a geometry change moves both.
static void dbg_gcode_order_fp(const double print_z,
                               const std::vector<GCode::ExtrusionOrder::ExtruderExtrusions> &extrusions)
{
    using namespace GCode::ExtrusionOrder;
    DetermFingerprint fp;
    size_t paths = 0;
    auto add = [&fp, &paths](const GCode::SmoothPath &path)
    {
        ++paths;
        for (const GCode::SmoothPathElement &element : path)
        {
            Points pts;
            pts.reserve(element.path.size());
            for (const Geometry::ArcWelder::Segment &segment : element.path)
                pts.push_back(segment.point);
            fp.add_path(pts, element.path_attributes.role);
        }
    };
    auto add_ranges = [&add](const std::vector<InfillRange> &ranges)
    {
        for (const InfillRange &range : ranges)
            for (const GCode::SmoothPath &path : range.items)
                add(path);
    };
    auto add_slices = [&add, &add_ranges](const std::vector<SliceExtrusions> &slices)
    {
        for (const SliceExtrusions &slice : slices)
        {
            for (const IslandExtrusions &island : slice.common_extrusions)
            {
                if (island.infill_first)
                    add_ranges(island.infill_ranges);
                for (const Perimeter &perimeter : island.perimeters)
                    add(perimeter.smooth_path);
                if (!island.infill_first)
                    add_ranges(island.infill_ranges);
            }
            add_ranges(slice.ironing_extrusions);
        }
    };
    for (const ExtruderExtrusions &extruder : extrusions)
    {
        for (const auto &skirt : extruder.skirt)
            add(skirt.second);
        for (const BrimPath &brim : extruder.brim)
            add(brim.path);
        for (const OverridenExtrusions &overriden : extruder.overriden_extrusions)
            add_slices(overriden.slices_extrusions);
        for (const NormalExtrusions &normal : extruder.normal_extrusions)
        {
            for (const SupportPath &support : normal.support_extrusions)
                add(support.path);
            add_slices(normal.slices_extrusions);
        }
    }
    dbg_log(DBG_PERIMETERS, print_z, "DETERM",
            "GCODE_ORDER_FP paths=%zu pts=%zu len=%.3fmm roles=%s hash=%016llx ord=%016llx", paths, fp.points,
            fp.length, fp.roles().c_str(), (unsigned long long) fp.hash, (unsigned long long) fp.ordered);
}

// The distance within which the spiral filter blends a layer's start into the previous layer and drops the
// travel to it: twice the largest nozzle, the filter's own smoothing radius.
static double spiral_blend_radius(const PrintConfig &config)
{
    return 2.0 * *std::max_element(config.nozzle_diameter.values.begin(), config.nozzle_diameter.values.end());
}

// First entity below the collection that is not itself a collection, or nullptr when it holds none.
static const ExtrusionEntity *first_extrusion_leaf(const ExtrusionEntityCollection &collection)
{
    for (const ExtrusionEntity *entity : collection.entities)
    {
        if (const auto *nested = dynamic_cast<const ExtrusionEntityCollection *>(entity))
        {
            if (const ExtrusionEntity *leaf = first_extrusion_leaf(*nested))
                return leaf;
        }
        else
            return entity;
    }
    return nullptr;
}

// In sequential mode, process_layer is called once per each object and its copy,
// therefore layers will contain a single entry and single_object_instance_idx will point to the copy of the object.
// In non-sequential mode, process_layer is called per each print_z height with all object and support layers accumulated.
// For multi-material prints, this routine minimizes extruder switches by gathering extruder specific extrusion paths
// and performing the extruder specific extrusions together.
LayerResult GCodeGenerator::process_layer(
    const Print &print,
    // Set of object & print layers of the same PrintObject and with the same print_z.
    const ObjectsLayerToPrint &layers, const LayerTools &layer_tools, const GCode::SmoothPathCaches &smooth_path_caches,
    const bool last_layer,
    // Pairs of PrintObject index and its instance index.
    const std::vector<const PrintInstance *> *ordering,
    // If set to size_t(-1), then print all copies of all objects.
    // Otherwise print a single copy of a single object.
    const size_t single_object_instance_idx)
{
    assert(!layers.empty());
    // Either printing all copies of all objects, or just a single copy of a single object.
    assert(single_object_instance_idx == size_t(-1) || layers.size() == 1);

    // First object, support and raft layer, if available.
    const Layer *object_layer = nullptr;
    const SupportLayer *support_layer = nullptr;
    const SupportLayer *raft_layer = nullptr;
    for (const ObjectLayerToPrint &l : layers)
    {
        if (l.object_layer && !object_layer)
            object_layer = l.object_layer;
        if (l.support_layer)
        {
            if (!support_layer)
                support_layer = l.support_layer;
            if (!raft_layer && support_layer->id() < support_layer->object()->slicing_parameters().raft_layers())
                raft_layer = support_layer;
        }
    }
    const Layer &layer = (object_layer != nullptr) ? *object_layer : *support_layer;
    LayerResult result{{}, layer.id(), false, last_layer, false};

    if (layer_tools.extruders.empty())
        // Nothing to extrude.
        return result;

    // Extract 1st object_layer and support_layer of this set of layers with an equal print_z.
    coordf_t print_z = layer.print_z + this->total_z_offset();
    bool first_layer = layer.id() == 0;
    unsigned int first_extruder_id = layer_tools.extruders.front();

    static PerfAccumTimer s_pl_sort, s_pl_init, s_pl_extrude;
    static int s_pl_count = 0;
    auto pl_t0 = std::chrono::steady_clock::now();

    const std::vector<InstanceToPrint> instances_to_print{
        sort_print_object_instances(layers, ordering, single_object_instance_idx)};

    // Initialize config with the 1st object to be printed at this layer.
    m_config.apply(layer.object()->config(), true);

    // Check whether it is possible to apply the spiral vase logic for this layer.
    // Just a reminder: A spiral vase mode is allowed for a single object, single material print only.
    m_enable_loop_clipping = true;
    m_spiral_layer = false;
    if (m_spiral_vase && layers.size() == 1 && support_layer == nullptr)
    {
        bool enable = (layer.id() > 0 || !print.has_brim()) &&
                      (layer.id() >= (size_t) print.config().skirt_height.value && !print.has_infinite_skirt());
        if (enable)
        {
            for (const LayerRegion *layer_region : layer.regions())
            {
                if (size_t(layer_region->region().config().bottom_solid_layers.value) > layer.id() ||
                    layer_region->perimeters().items_count() > 1u || layer_region->fills().items_count() > 0)
                {
                    enable = false;
                    break;
                }
                // The wall must be one closed loop: the spiral filter drops the travel to each layer's start,
                // which an open line turns into an extruding drag across the part.
                if (layer_region->perimeters().items_count() == 1u &&
                    dynamic_cast<const ExtrusionLoop *>(first_extrusion_leaf(layer_region->perimeters())) == nullptr)
                {
                    DBG_COUNT("SPIRAL_GATE_NOT_LOOP");
                    enable = false;
                    break;
                }
            }
        }
        result.spiral_vase_enable = enable;
        m_spiral_layer = enable;
        // If we're going to apply spiralvase to this layer, disable loop clipping.
        m_enable_loop_clipping = !enable;
    }

    // The first layer's height is its own thickness, without the build plate's Z offset under it
    const float height = first_layer ? static_cast<float>(layer.print_z) : static_cast<float>(print_z) - m_last_layer_z;

    s_pl_sort.add(pl_t0, std::chrono::steady_clock::now());
    auto pl_t1 = std::chrono::steady_clock::now();

    using GCode::ExtrusionOrder::ExtruderExtrusions;
    std::vector<ExtruderExtrusions> extrusions{
        this->get_sorted_extrusions(print, layers, layer_tools, instances_to_print, smooth_path_caches, first_layer)};

    s_pl_sort.add(pl_t1, std::chrono::steady_clock::now());
    pl_t0 = std::chrono::steady_clock::now();

    if (extrusions.empty())
    {
        return result;
    }
    if (debug_enabled(DBG_PERIMETERS))
        dbg_gcode_order_fp(print_z, extrusions);

    const auto optional_first_segment{GCode::ExtrusionOrder::get_first_point(extrusions)};
    if (!optional_first_segment)
    {
        return result;
    }
    const Geometry::ArcWelder::Segment &first_segment{*optional_first_segment};
    const Vec3crd first_point{
        to_3d(first_segment.point, scaled(print_z + (first_segment.height_fraction - 1.0) * height))};
    const PrintInstance *first_instance{get_first_instance(extrusions, instances_to_print)};
    m_label_objects.update(first_instance);

    // A calibration test's value for this layer, before the layer change, whose retraction is then the new layer's
    begin_calibration_layer(m_calibration_state, print, m_writer, object_layer, first_layer);

    std::string gcode;
    gcode.reserve(16384);

    assert(is_decimal_separator_point()); // for the sprintfs

    // add tag for processor
    // Include the layer number in the LAYER_CHANGE comment. m_layer_index starts at -1 and is
    // incremented in change_layer() below, so +2 gives the 1-based layer number.
    gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Layer_Change) + ":" +
             std::to_string(m_layer_index + 2) + "\n";
    // export layer z
    gcode += std::string(";Z:") + float_to_string_decimal_point(print_z) + "\n";

    // export layer height
    // Round to 4 decimal places to clean up floating point artifacts (0.333302 -> 0.3333)
    const double rounded_height = std::round(height * 10000.0) / 10000.0;
    gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) +
             float_to_string_decimal_point(rounded_height) + "\n";

    // update caches
    const coordf_t previous_layer_z{m_last_layer_z};
    m_last_layer_z = static_cast<float>(print_z);
    m_max_layer_z = std::max(m_max_layer_z, m_last_layer_z);
    m_last_height = height;

    // Set new layer - this will change Z and force a retraction if retract_layer_change is enabled.
    if (!first_layer && !print.config().before_layer_gcode.value.empty())
    {
        DynamicConfig config;
        config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index + 1));
        config.set_key_value("layer_z", new ConfigOptionFloat(print_z));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        gcode += this->placeholder_parser_process("before_layer_gcode", print.config().before_layer_gcode.value,
                                                  m_writer.extruder()->id(), &config) +
                 "\n";
    }

    // Initialize avoid crossing perimeters before a layer change.
    if (!instances_to_print.empty() && instances_to_print.front().print_object.config().avoid_crossing_perimeters)
    {
        const InstanceToPrint instance_to_print{instances_to_print.front()};
        this->m_avoid_crossing_perimeters.init_layer(*layers[instance_to_print.object_layer_to_print_id].layer());
        this->set_origin(unscale(first_instance->shift));

        const GCode::PrintObjectInstance next_instance{&instances_to_print.front().print_object,
                                                       int(instances_to_print.front().instance_id)};
        if (m_current_instance != next_instance)
        {
            m_avoid_crossing_perimeters.use_external_mp_once = true;
        }
    }

    gcode += this->change_layer(previous_layer_z, print_z, result.spiral_vase_enable, first_point.head<2>(),
                                first_layer); // this will increase m_layer_index
    m_layer = &layer;

    // Reset manual fan speed tracking so the first feature of each layer always emits a marker.
    // CoolingBuffer processes layers independently and needs a marker to set the correct fan speed.
    m_current_manual_fan_speed.reset();
    if (this->line_distancer_is_required(layer_tools.extruders) && this->m_layer != nullptr &&
        this->m_layer->lower_layer != nullptr)
        m_travel_obstacle_tracker.init_layer(layer, layers);

    m_object_layer_over_raft = false;
    if (!first_layer && !print.config().layer_gcode.value.empty())
    {
        DynamicConfig config;
        config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
        config.set_key_value("layer_z", new ConfigOptionFloat(print_z));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        gcode += this->placeholder_parser_process("layer_gcode", print.config().layer_gcode.value,
                                                  m_writer.extruder()->id(), &config) +
                 "\n";
    }

    if (!first_layer && !m_second_layer_things_done)
    {
        // Transition from 1st to 2nd layer. Adjust nozzle temperatures as prescribed by the nozzle dependent
        // first_layer_temperature vs. temperature settings.
        for (const Extruder &extruder : m_writer.extruders())
        {
            // A sequential print sets temperatures outside a tool change for the tools its regions name, as the
            // start block does. A tool no region names is left alone here unless a tool change sets its
            // temperature (single extruder multi material, or ooze prevention cooling it).
            if (std::binary_search(m_sequential_unnamed_tools.begin(), m_sequential_unnamed_tools.end(),
                                   extruder.id()) &&
                !print.config().single_extruder_multi_material.value &&
                !(m_ooze_prevention.enable &&
                  ooze_prevention_cools_tool(print.config().idle_temperature,
                                             print.config().standby_temperature_delta.value, extruder.id())))
            {
                const int temperature = print.config().temperature.get_at(extruder.id());
                if (temperature > 0 && temperature != print.config().first_layer_temperature.get_at(extruder.id()))
                    DBG_COUNT("SEQUENTIAL_LAYER_TEMPERATURE_SKIPPED");
                continue;
            }
            const bool active = extruder.id() == m_writer.extruder()->id();
            if (!active)
            {
                // In single extruder multi material mode, set the temperature for the current extruder only.
                if (print.config().single_extruder_multi_material.value)
                    continue;
                // A tool that ooze prevention cools is heated again when it is next selected.
                if (m_ooze_prevention.enable &&
                    ooze_prevention_cools_tool(print.config().idle_temperature,
                                               print.config().standby_temperature_delta.value, extruder.id()))
                    continue;
            }
            int temperature = print.config().temperature.get_at(extruder.id());
            if (temperature > 0 && (temperature != print.config().first_layer_temperature.get_at(extruder.id())))
            {
                gcode += m_writer.set_temperature(temperature, false, extruder.id());
                // Ooze prevention does not cool this inactive tool, so it is set here as with ooze prevention off.
                if (m_ooze_prevention.enable && !active)
                    DBG_COUNT("OOZE_LAYER_TEMPERATURE_FOR_UNCOOLED_TOOL");
            }
        }

        // Bed temperature for layers from the 2nd layer is based on the first printing
        // extruder on the layer or on the extruded in bed_temperature_extruder.
        const int num_extruders = print.config().nozzle_diameter.values.size();
        const int bed_temperature_extruder = print.config().bed_temperature_extruder;
        const bool use_first_extruder = bed_temperature_extruder <= 0 || bed_temperature_extruder > num_extruders;
        const int bed_ext_id = use_first_extruder ? first_extruder_id : bed_temperature_extruder - 1;
        const int bed_temperature = print.config().bed_temperature.get_at(bed_ext_id);
        // 0 means "don't change" - keep first layer temp (matches nozzle behavior)
        if (bed_temperature > 0 && bed_temperature != print.config().first_layer_bed_temperature.get_at(bed_ext_id))
            gcode += m_writer.set_bed_temperature(bed_temperature);

        // Mark the temperature transition from 1st to 2nd layer to be finished.
        m_second_layer_things_done = true;
    }

    // A calibration test's band command, behind the commands of the layer's start and before its first extrusion
    if (m_calibration_schedule)
    {
        const std::optional<double> slice_z = object_layer != nullptr ? std::optional<double>(object_layer->slice_z)
                                                                      : std::nullopt;
        gcode += m_calibration_schedule->at_layer(slice_z, print_z, m_writer, print.config());
    }
    // The ;CAL set line of a layer on which a test's value by band changed
    if (m_calibration_state)
        gcode += m_calibration_state->at_layer(print_z);

    // The obstacle map holds every object on the layer as soon as one object routes around
    // curled overhangs: a travel of that object may cross any of them.
    if (std::any_of(layers.begin(), layers.end(),
                    [](const ObjectLayerToPrint &layer_to_print)
                    {
                        return layer_to_print.object() != nullptr &&
                               layer_to_print.object()->config().avoid_crossing_curled_overhangs;
                    }))
    {
        m_avoid_crossing_curled_overhangs.clear();
        for (const ObjectLayerToPrint &layer_to_print : layers)
        {
            if (layer_to_print.object() == nullptr)
                continue;
            for (const auto &instance : layer_to_print.object()->instances())
            {
                m_avoid_crossing_curled_overhangs.add_obstacles(layer_to_print.object_layer, instance.shift);
                m_avoid_crossing_curled_overhangs.add_obstacles(layer_to_print.support_layer, instance.shift);
            }
        }
    }

    const bool has_custom_gcode_to_emit = single_object_instance_idx == size_t(-1) &&
                                          layer_tools.custom_gcode != nullptr;
    const int extruder_id_for_custom_gcode = int(layer_tools.extruder_needed_for_color_changer) - 1;

    if (has_custom_gcode_to_emit && extruder_id_for_custom_gcode == -1)
    {
        // Normal (non-sequential) print with some custom code without picking a specific extruder before it.
        // If we don't need to pick a specific extruder before the color change, we can just emit a custom g-code.
        // Otherwise, we will emit the g-code after picking the specific extruder.

        if (layer_tools.custom_gcode->type == CustomGCode::ColorChange)
        {
            // The colour change waits for the layer's first extrusion, where its script runs and its text is
            // written, so the script reads and reports the state there.
            m_held_color_changes.push_back({layer_tools.custom_gcode, m_layer_index});
        }
        else
        {
            // A pause or a custom G-code is for every object, but a printer may skip the lines of a cancelled
            // object's label. The open label stops here and the layer's first travel or extrusion starts it again.
            if (print.config().gcode_label_objects.value != LabelObjectsStyle::Disabled)
                gcode += m_label_objects.maybe_stop_instance();
            gcode += ProcessLayer::emit_custom_gcode_per_print_z(*this, *layer_tools.custom_gcode,
                                                                 m_writer.extruder()->id(), print.config());
        }
    }

    this->set_origin({0, 0});
    this->m_moved_to_first_layer_point = false;

    // Extrude the skirt, brim, support, perimeters, infill ordered by the extruders.
    s_pl_init.add(pl_t0, std::chrono::steady_clock::now());
    pl_t0 = std::chrono::steady_clock::now();

    for (ExtruderExtrusions &extruder_extrusions : extrusions)
    {
        gcode += (layer_tools.has_wipe_tower && m_wipe_tower)
                     ? m_wipe_tower->tool_change(*this, extruder_extrusions.extruder_id,
                                                 extruder_extrusions.extruder_id == layer_tools.extruders.back())
                     : this->set_extruder(extruder_extrusions.extruder_id, print_z);

        // let analyzer tag generator aware of a role type change
        if (layer_tools.has_wipe_tower && m_wipe_tower)
            m_last_processor_extrusion_role = GCodeExtrusionRole::WipeTower;

        if (has_custom_gcode_to_emit && extruder_id_for_custom_gcode == int(extruder_extrusions.extruder_id))
        {
            assert(m_writer.extruder()->id() == extruder_id_for_custom_gcode);
            assert(m_held_color_changes.empty());
            // Now we have picked the right extruder, so we can emit the custom g-code. A colour change is for every
            // object, but a printer may skip the lines of a cancelled object's label. The open label stops here and
            // the next extrusion starts it again.
            if (print.config().gcode_label_objects.value != LabelObjectsStyle::Disabled)
                gcode += m_label_objects.maybe_stop_instance();
            gcode += ProcessLayer::emit_custom_gcode_per_print_z(*this, *layer_tools.custom_gcode,
                                                                 m_writer.extruder()->id(), print.config());
        }

        if (!extruder_extrusions.skirt.empty() || !extruder_extrusions.brim.empty())
        {
            gcode += m_label_objects.maybe_stop_instance();
            this->m_label_objects.update(nullptr);
        }

        if (!this->m_moved_to_first_layer_point)
        {
            const Point shift{first_instance->shift};
            this->set_origin(unscale(shift));

            const GCode::PrintObjectInstance next_instance{&instances_to_print.front().print_object,
                                                           int(instances_to_print.front().instance_id)};
            if (m_current_instance != next_instance)
            {
                m_avoid_crossing_perimeters.use_external_mp_once = true;
            }

            const double writer_z{m_writer.get_position().z()};
            const double previous_z{first_travel_start_z(writer_z, m_assumed_start_z, print_z)};
            if (m_assumed_start_z && *m_assumed_start_z == writer_z &&
                writer_z > std::numeric_limits<double>::epsilon())
            {
                DBG_COUNT("FIRST_TRAVEL_UNKNOWN_Z_POSITIVE_OFFSET");
            }
            // The assumed Z serves only the print's first travel.
            m_assumed_start_z.reset();

            gcode += this->travel_to_first_position(first_point - to_3d(shift, 0), previous_z, ExtrusionRole::Mixed,
                                                    [this]()
                                                    {
                                                        if (m_writer.multiple_extruders)
                                                        {
                                                            return std::string{""};
                                                        }
                                                        return m_label_objects.maybe_change_instance(m_writer);
                                                    });
            this->set_origin({0, 0});
        }

        if (!extruder_extrusions.skirt.empty())
        {
            this->m_label_objects.update(nullptr);

            m_avoid_crossing_perimeters.use_external_mp();
            Flow layer_skirt_flow = print.skirt_flow().with_height(
                float(m_skirt_done.back() - (m_skirt_done.size() == 1 ? 0. : m_skirt_done[m_skirt_done.size() - 2])));
            double mm3_per_mm = layer_skirt_flow.mm3_per_mm();
            for (const auto &[_, smooth_path] : extruder_extrusions.skirt)
            {
                // Adjust flow according to this layer's layer height.
                // The skirt is shared by all objects, so it prints at the first object's
                // support_material_speed.
                gcode += this->extrude_skirt(
                    smooth_path,
                    // Override of skirt extrusion parameters. extrude_skirt() will fill in the extrusion width.
                    ExtrusionFlow{mm3_per_mm, 0., layer_skirt_flow.height()});
            }
            m_avoid_crossing_perimeters.use_external_mp(false);
            // Allow a straight travel move to the first object point if this is the first layer (but don't in next layers).
            if (first_layer && extruder_extrusions.skirt.front().first == 0)
                m_avoid_crossing_perimeters.disable_once();
        }

        if (!extruder_extrusions.brim.empty())
        {
            m_avoid_crossing_perimeters.use_external_mp();

            this->use_project_flow_ratio();
            for (const GCode::ExtrusionOrder::BrimPath &brim_path : extruder_extrusions.brim)
            {
                gcode += this->extrude_smooth_path(brim_path.path, brim_path.is_loop, "brim",
                                                   m_config.support_material_speed.value);
            }
            m_avoid_crossing_perimeters.use_external_mp(false);
            // Allow a straight travel move to the first object point.
            m_avoid_crossing_perimeters.disable_once();
        }

        m_label_objects.update(first_instance);

        if (!extruder_extrusions.overriden_extrusions.empty())
        {
            // Extrude wipes.
            size_t gcode_size_old = gcode.size();
            for (std::size_t i{0}; i < instances_to_print.size(); ++i)
            {
                const InstanceToPrint &instance{instances_to_print[i]};
                using GCode::ExtrusionOrder::OverridenExtrusions;
                OverridenExtrusions &overriden_extrusions{extruder_extrusions.overriden_extrusions[i]};
                if (is_empty(overriden_extrusions.slices_extrusions))
                {
                    continue;
                }
                this->initialize_instance(instance, layers[instance.object_layer_to_print_id], i == 0);
                gcode += this->extrude_slices(instance, layers[instance.object_layer_to_print_id],
                                              overriden_extrusions.slices_extrusions);
            }
            if (gcode_size_old < gcode.size())
            {
                gcode += "; PURGING FINISHED\n";
            }
        }

        // Extrude normal extrusions.
        for (std::size_t i{0}; i < instances_to_print.size(); ++i)
        {
            const InstanceToPrint &instance{instances_to_print[i]};
            using GCode::ExtrusionOrder::SupportPath;
            const std::vector<SupportPath> &support_extrusions{
                extruder_extrusions.normal_extrusions[i].support_extrusions};
            const ObjectLayerToPrint &layer_to_print{layers[instance.object_layer_to_print_id]};
            std::vector<SliceExtrusions> &slices_extrusions{extruder_extrusions.normal_extrusions[i].slices_extrusions};

            if (support_extrusions.empty() && is_empty(slices_extrusions))
            {
                continue;
            }
            this->initialize_instance(instance, layers[instance.object_layer_to_print_id], i == 0);

            if (!support_extrusions.empty())
            {
                m_layer = layer_to_print.support_layer;
                m_object_layer_over_raft = false;
                gcode += this->extrude_support(support_extrusions);
            }

            gcode += this->extrude_slices(instance, layer_to_print, slices_extrusions);
        }
        this->set_origin(0.0, 0.0);
    }

    BOOST_LOG_TRIVIAL(trace) << "Exported layer " << layer.id() << " print_z " << print_z << log_memory_info();

    s_pl_extrude.add(pl_t0, std::chrono::steady_clock::now());
    s_pl_count++;
    if (last_layer)
    {
        perf_print("[TIMING]   process_layer breakdown (%d layers):\n"
                   "[TIMING]     sort/get_ext:   %7.1fms\n"
                   "[TIMING]     layer_init:     %7.1fms\n"
                   "[TIMING]     extrude:        %7.1fms\n",
                   s_pl_count, s_pl_sort.ms(), s_pl_init.ms(), s_pl_extrude.ms());
        s_pl_sort.reset();
        s_pl_init.reset();
        s_pl_extrude.reset();
        s_pl_count = 0;
    }

    result.gcode = std::move(gcode);
    result.cooling_buffer_flush = object_layer || raft_layer || last_layer;
    return result;
}

static const auto comment_perimeter = "perimeter"sv;

void GCodeGenerator::initialize_instance(const InstanceToPrint &print_instance,
                                         const ObjectLayerToPrint &layer_to_print, const bool is_first)
{
    const PrintObject &print_object = print_instance.print_object;

    m_config.apply(print_object.config(), true);
    m_layer = layer_to_print.layer();
    const Point &offset = print_object.instances()[print_instance.instance_id].shift;
    GCode::PrintObjectInstance next_instance = {&print_object, int(print_instance.instance_id)};

    if (print_object.config().avoid_crossing_perimeters && !is_first)
    {
        m_avoid_crossing_perimeters.init_layer(*m_layer);

        // When starting a new object, use the external motion planner for the first travel move.
        if (m_current_instance != next_instance)
        {
            m_avoid_crossing_perimeters.use_external_mp_once = true;
        }
    }

    m_current_instance = next_instance;

    this->set_origin(unscale(offset));
    m_label_objects.update(&print_instance.print_object.instances()[print_instance.instance_id]);
}

std::string GCodeGenerator::extrude_slices(const InstanceToPrint &print_instance,
                                           const ObjectLayerToPrint &layer_to_print,
                                           std::vector<SliceExtrusions> &slices_extrusions)
{
    const PrintObject &print_object = print_instance.print_object;

    m_layer = layer_to_print.layer();
    // To control print speed of the 1st object layer printed over raft interface.
    m_object_layer_over_raft = layer_to_print.object_layer && layer_to_print.object_layer->id() > 0 &&
                               print_object.slicing_parameters().raft_layers() == layer_to_print.object_layer->id();

    std::string gcode;

    for (SliceExtrusions &slice_extrusions : slices_extrusions)
    {
        for (IslandExtrusions &island_extrusions : slice_extrusions.common_extrusions)
        {
            // Emit island boundary area for perimeters (fills emit their own via _extrude)
            if (island_extrusions.island_area_mm2 > 0.0f &&
                std::abs(m_last_region_area - island_extrusions.island_area_mm2) > 0.001f)
            {
                m_last_region_area = island_extrusions.island_area_mm2;
                gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Region_Area) +
                         float_to_string_decimal_point(m_last_region_area) + "\n";
            }

            if (island_extrusions.infill_first)
            {
                gcode += this->extrude_infill_ranges(island_extrusions.infill_ranges, "infill");
                gcode += this->extrude_perimeters(*island_extrusions.region, island_extrusions.perimeters,
                                                  print_instance);
            }
            else
            {
                gcode += this->extrude_perimeters(*island_extrusions.region, island_extrusions.perimeters,
                                                  print_instance);
                gcode += this->extrude_infill_ranges(island_extrusions.infill_ranges, "infill");
            }
        }

        gcode += this->extrude_infill_ranges(slice_extrusions.ironing_extrusions, "ironing");
    }

    return gcode;
}

void GCodeGenerator::apply_print_config(const PrintConfig &print_config)
{
    m_writer.apply_print_config(print_config);
    m_config.apply(print_config);
}

void GCodeGenerator::append_full_config(const Print &print, std::string &str)
{
    std::vector<std::pair<std::string, std::string>> config;
    encode_full_config(print, config);
    for (const auto &[key, value] : config)
    {
        str += "; " + key + " = " + value + "\n";
    }
}

void GCodeGenerator::encode_full_config(const Print &print, std::vector<std::pair<std::string, std::string>> &config)
{
    const DynamicPrintConfig &cfg = print.full_print_config();
    // Sorted list of config keys, which shall not be stored into the G-code. Initializer list.
    static constexpr auto banned_keys = {"compatible_printers"sv, "compatible_prints"sv,
                                         // Print host credentials must not land in the exported G-code.
                                         "print_host"sv, "printhost_apikey"sv, "printhost_cafile"sv};
    assert(std::is_sorted(banned_keys.begin(), banned_keys.end()));
    auto is_banned = [](const std::string &key)
    {
        return std::binary_search(banned_keys.begin(), banned_keys.end(), key);
    };
    config.reserve(config.size() + cfg.keys().size());
    // The block is a settings file: a version without build plate lists prints from it
    for (const std::string &key : cfg.keys())
    {
        if (!is_banned(key))
            config.emplace_back(key, cfg.opt_saved_text(key));
    }
    config.shrink_to_fit();
}

void GCodeGenerator::set_extruders(const std::vector<unsigned int> &extruder_ids)
{
    m_writer.set_extruders(extruder_ids);
    // A calibration test that sets the retraction by band sizes the wipe for its longest and slowest band, and limits
    // a wipe along a wall
    GCode::WipeOfTest test;
    if (m_calibration_state)
    {
        test.longest_retraction = m_calibration_state->largest(CalibrationStateId::RetractionLength).value_or(0.);
        test.slowest_retraction = m_calibration_state->smallest(CalibrationStateId::RetractionSpeed).value_or(0.);
        test.longest_path = m_calibration_wipe_limit;
    }
    m_wipe.init(this->config(), extruder_ids, test);
}

void GCodeGenerator::set_origin(const Vec2d &pointf)
{
    // if origin increases (goes towards right), last_pos decreases because it goes towards left
    const auto offset = Point::new_scale(m_origin - pointf);
    if (last_position.has_value())
        *(this->last_position) += offset;

    m_wipe.offset_path(offset);
    m_origin = pointf;
}

std::string GCodeGenerator::preamble()
{
    std::string gcode = m_writer.preamble();

    /*  Perform a *silent* move to the total Z offset: we need this to initialize the Z
        position of our writer object so that any initial lift taking place
        before the first layer change will raise the extruder from the correct
        initial Z instead of 0.  */
    m_writer.travel_to_z(this->total_z_offset());
    // No move was emitted, so this Z is assumed, not known.
    m_assumed_start_z = m_writer.get_position().z();

    return gcode;
}

// called by GCodeGenerator::process_layer()
std::string GCodeGenerator::change_layer(coordf_t previous_layer_z, coordf_t print_z, bool vase_mode,
                                         const Point &first_point, const bool first_layer)
{
    std::string gcode;
    if (m_layer_count > 0)
        // Increment a progress bar indicator.
        gcode += m_writer.update_progress(++m_layer_index, m_layer_count);

    // Reset interlocking flow tracker so first interlocking perimeter on each layer gets a comment
    m_last_interlocking_flow_multiplier = -1.0;

    // Set first layer travel speed override if configured
    if (first_layer && m_config.first_layer_travel_speed.value > 0)
    {
        double travel_speed = m_config.get_abs_value("first_layer_travel_speed", m_config.travel_speed.value);
        m_writer.set_travel_speed_override(travel_speed);
    }
    else
    {
        // Clear override for non-first layers
        m_writer.set_travel_speed_override(0);
    }

    if (m_writer.multiple_extruders)
    {
        gcode += m_label_objects.maybe_change_instance(m_writer);
    }

    const unsigned extruder_id{m_writer.extruder()->id()};
    const bool do_ramping_layer_change = (this->last_position && !vase_mode && print_z > previous_layer_z &&
                                          this->m_config.travel_ramping_lift.get_at(extruder_id) &&
                                          this->m_config.travel_slope.get_at(extruder_id) > 0 &&
                                          this->m_config.travel_slope.get_at(extruder_id) < 90);

    const Vec3d to{to_3d(unscaled(first_point), print_z)};
    if (vase_mode)
    {
        // A spiral layer change carries no retract: the spiral filter drops the short travel to the layer's
        // start and blends it into the previous layer, so a retract would stay behind in place at the seam.
        // A start farther than the blend radius (the loop moved because a region of the part ended) is a
        // real travel the filter keeps, so it is retracted, without a wipe, whose moves the filter drops.
        if (this->last_position &&
            (this->point_to_gcode(*this->last_position) - unscaled(first_point)).norm() > spiral_blend_radius(m_config))
        {
            DBG_COUNT("SPIRAL_START_TRAVEL");
            gcode += m_writer.retract();
        }
    }
    else if (this->last_position && print_z > previous_layer_z && !EXTRUDER_CONFIG(retract_layer_change))
    {
        const Vec3d from{to_3d(this->point_to_gcode(*this->last_position), previous_layer_z)};
        const Polyline xy_path{this->get_layer_change_xy_path(from, to)};

        if (this->needs_retraction(xy_path, ExtrusionRole::Mixed))
        {
            gcode += this->retract_and_wipe();
        }
    }
    else
    {
        gcode += this->retract_and_wipe();
    }

    if (do_ramping_layer_change)
    {
        // A calibration test's layer change ramps toward the lift here, and the move to the layer's start adds none
        if (m_calibration_state)
            DBG_COUNT("CAL_LAYER_CHANGE_LIFT_RAMPED");
        // Must be determined again after possible wipe.
        const Vec3d from{to_3d(this->point_to_gcode(*this->last_position), previous_layer_z)};

        gcode += this->get_ramping_layer_change_gcode(from, to, extruder_id);
        // The ramp ends above the layer when its lift is higher than the layer change. The head comes down to the
        // layer's height here, at the layer's first point, as after a simple layer change. The layer's custom G-code
        // and tool change then start at the height they read.
        gcode += this->writer().travel_to_z(to.z(), "layer change");

        this->writer().update_position(to);
        this->last_position = this->gcode_to_point(unscaled(first_point));
        m_assumed_start_z.reset();
    }
    else
    {
        if (!first_layer)
        {
            gcode += this->writer().travel_to_z_force(print_z, "simple layer change");
        }
        else
        {
            Vec3d position{this->writer().get_position()};
            const bool start_z_assumed = m_assumed_start_z && *m_assumed_start_z == position.z();
            position.z() = position.z() + this->total_z_offset();
            this->writer().update_position(position);
            // The added offset keeps an assumed Z assumed; a Z set by anything else stays known.
            if (start_z_assumed)
                m_assumed_start_z = position.z();
            else
                m_assumed_start_z.reset();
        }
    }

    // forget last wiping path as wiping after raising Z is pointless
    m_wipe.reset_path();

    return gcode;
}

std::string GCodeGenerator::extrude_smooth_path(const GCode::SmoothPath &smooth_path, const bool is_loop,
                                                const std::string_view description, const double speed,
                                                const std::size_t wipe_offset)
{
    std::string gcode;

    // Extrude along the smooth path.
    bool is_bridge_extruded = false;
    EmitModifiers emit_modifiers = EmitModifiers::create_with_disabled_emits();
    for (auto el_it = smooth_path.begin(); el_it != smooth_path.end(); ++el_it)
    {
        const auto next_el_it = next(el_it);

        // By default, GCodeGenerator::_extrude() emit markers _BRIDGE_FAN_START, _BRIDGE_FAN_END and _RESET_FAN_SPEED for every extrusion.
        // Together with split extrusions because of different ExtrusionAttributes, this could flood g-code with those markers and then
        // produce an unnecessary number of duplicity M106.
        // To prevent this, we control when each marker should be emitted by EmitModifiers, which allows determining when a bridge starts and ends,
        // even when it is split into several extrusions.
        if (el_it->path_attributes.role.is_bridge())
        {
            emit_modifiers.emit_bridge_fan_start = !is_bridge_extruded;
            emit_modifiers.emit_bridge_fan_end = next_el_it == smooth_path.end() ||
                                                 !next_el_it->path_attributes.role.is_bridge();
            is_bridge_extruded = true;
        }
        else if (is_bridge_extruded)
        {
            emit_modifiers.emit_bridge_fan_start = false;
            emit_modifiers.emit_bridge_fan_end = false;
            is_bridge_extruded = false;
        }

        // Ensure that just for the last extrusion from the smooth path, the fan speed will be reset back
        // to the value calculated by the CoolingBuffer.
        if (next_el_it == smooth_path.end())
        {
            emit_modifiers.emit_fan_speed_reset = true;
        }

        gcode += this->_extrude(el_it->path_attributes, el_it->path, description, speed, emit_modifiers);
    }

    // reset acceleration
    gcode += m_writer.set_print_acceleration(fast_round_up<unsigned int>(m_config.default_acceleration.value));

    if (!is_loop && wipe_offset > 0)
    {
        throw std::runtime_error("Wipe offset is not supported for non looped paths!");
    }

    // set_path drops the path when wiping is off; the copies are only made when it is on.
    if (!m_wipe.enabled())
        m_wipe.reset_path();
    else if (is_loop)
    {
        GCode::SmoothPath wipe{smooth_path.begin() + wipe_offset, smooth_path.end()};
        m_wipe.set_path(std::move(wipe));
    }
    else
    {
        GCode::SmoothPath reversed_smooth_path{smooth_path};
        GCode::reverse(reversed_smooth_path);
        m_wipe.set_path(std::move(reversed_smooth_path));
    }

    return gcode;
}

std::string GCodeGenerator::extrude_skirt(GCode::SmoothPath smooth_path, const ExtrusionFlow &extrusion_flow_override)
{
    this->use_project_flow_ratio();
    // Extrude along the smooth path.
    std::string gcode;
    for (GCode::SmoothPathElement &el : smooth_path)
    {
        // Override extrusion parameters.
        el.path_attributes.mm3_per_mm = extrusion_flow_override.mm3_per_mm;
        el.path_attributes.height = extrusion_flow_override.height;
    }

    gcode += this->extrude_smooth_path(smooth_path, true, "skirt"sv, m_config.support_material_speed.value);

    return gcode;
}

std::string GCodeGenerator::extrude_infill_ranges(const std::vector<InfillRange> &infill_ranges,
                                                  const std::string &comment)
{
    std::string gcode{};
    for (const InfillRange &infill_range : infill_ranges)
    {
        if (!infill_range.items.empty())
        {
            this->m_config.apply(infill_range.region->config());
            for (const GCode::SmoothPath &path : infill_range.items)
            {
                gcode += this->extrude_smooth_path(path, false, comment, -1.0);
            }
        }
    }

    return gcode;
}

// Nip/Tuck seams: offsets external perimeter path inward at the seam
// to create a V-shaped channel that hides start/stop blobs. The first inner perimeter gets
// trimmed to fit the notch so remaining perimeters are unaffected.

// Subdivide segments in a SmoothPath region to ensure no segment exceeds max_len (scaled).
// Operates on the path in-place. Returns the number of points inserted.
static size_t subdivide_smooth_path_region(Geometry::ArcWelder::Path &path, size_t start_idx, size_t end_idx,
                                           double max_len)
{
    size_t inserted = 0;
    for (size_t i = start_idx; i < end_idx && i < path.size(); ++i)
    {
        if (i == 0)
            continue;
        const Vec2d seg = (path[i].point - path[i - 1].point).cast<double>();
        const double seg_len = seg.norm();
        if (seg_len > max_len * 1.5)
        {
            const int n_splits = static_cast<int>(std::ceil(seg_len / max_len));
            const Vec2d step = seg / n_splits;
            // Linearize if arc
            const float orig_e_fraction = path[i].e_fraction;
            const float orig_h_fraction = path[i].height_fraction;
            std::vector<Geometry::ArcWelder::Segment> new_segs;
            for (int j = 1; j < n_splits; ++j)
            {
                Geometry::ArcWelder::Segment s;
                s.point = path[i - 1].point + (step * j).cast<coord_t>();
                s.radius = 0; // linearize
                s.e_fraction = orig_e_fraction;
                s.height_fraction = orig_h_fraction;
                new_segs.push_back(s);
            }
            path.insert(path.begin() + i, new_segs.begin(), new_segs.end());
            const size_t count = new_segs.size();
            inserted += count;
            end_idx += count;
            i += count; // skip past inserted points
        }
    }
    return inserted;
}

// Direction of travel at one end of the seam: leaving the seam for the path start, arriving at
// the seam for the path end. Taken as the chord from the seam over at least min_len_scaled of
// path, walked across smooth-path elements, so a sub-width stub segment at the seam (the seam
// placed a few microns before a vertex) cannot set it. Zero when the path has no extent.
static Vec2d seam_end_direction(const GCode::SmoothPath &smooth_path, bool from_start, double min_len_scaled)
{
    bool have_origin = false;
    Point origin, last, reach;
    double acc = 0;
    auto visit = [&](const Point &p) -> bool
    {
        if (!have_origin)
        {
            origin = last = reach = p;
            have_origin = true;
            return true;
        }
        acc += (p - last).cast<double>().norm();
        last = reach = p;
        return acc < min_len_scaled;
    };
    bool go = true;
    if (from_start)
    {
        for (auto it = smooth_path.begin(); go && it != smooth_path.end(); ++it)
            for (auto sit = it->path.begin(); go && sit != it->path.end(); ++sit)
                go = visit(sit->point);
    }
    else
    {
        for (auto it = smooth_path.rbegin(); go && it != smooth_path.rend(); ++it)
            for (auto sit = it->path.rbegin(); go && sit != it->path.rend(); ++sit)
                go = visit(sit->point);
    }
    if (!have_origin)
        return Vec2d::Zero();
    if (acc < min_len_scaled)
        DBG_COUNT("SEAM_NOTCH_DIR_SHORT");
    Vec2d dir = (reach - origin).cast<double>();
    if (!from_start)
        dir = -dir;
    if (dir.squaredNorm() < 1e-10)
        return Vec2d::Zero();
    dir.normalize();
    return dir;
}

// Compute the inward direction at the seam point of an external perimeter loop.
// The seam is at path start (first point) and path end (last point) of the open SmoothPath.
// Returns a unit vector pointing toward the interior of the part.
static Vec2d compute_seam_inward_direction(const GCode::SmoothPath &smooth_path, bool reversed, double min_len_scaled)
{
    // Travel directions leaving and arriving at the seam, each a chord over one extrusion width
    Vec2d dir_start = seam_end_direction(smooth_path, true, min_len_scaled);
    Vec2d dir_end = seam_end_direction(smooth_path, false, min_len_scaled);

    if (dir_start.squaredNorm() < 1e-10 || dir_end.squaredNorm() < 1e-10)
        return Vec2d::Zero();

    // Bisector of the two directions at the seam
    // dir_start points AWAY from seam (forward), dir_end points TOWARD seam (forward)
    // The "opening" angle bisector is: dir_start - dir_end (points away from the V opening)
    Vec2d bisect = (dir_start - dir_end);
    if (bisect.squaredNorm() < 1e-10)
    {
        // Directions are nearly parallel: use the perpendicular to the path direction
        bisect = Vec2d(-dir_start.y(), dir_start.x());
    }
    bisect.normalize();

    // Determine which side is interior using winding.
    // For a CCW contour (not reversed), the interior is to the LEFT of travel direction.
    // LEFT of dir_start = rotate 90 deg CCW = (-dir_start.y, dir_start.x)
    Vec2d left_of_start = Vec2d(-dir_start.y(), dir_start.x());

    // If reversed (CW hole printed as CCW, or CCW contour printed CW), interior is RIGHT.
    if (reversed)
        left_of_start = -left_of_start;

    // Make bisect point toward interior
    if (bisect.dot(left_of_start) < 0)
        bisect = -bisect;

    return bisect;
}

// One V leg of the notch: a linear inward ramp from full depth at the seam to zero at
// leg_len_scaled along the path, walked from the path start or from the path end. The walk
// crosses smooth-path elements, so a loop split by width or overhang changes near the seam
// still gets the whole leg; the junction point two elements share is offset in both copies,
// which keeps the path continuous.
static void apply_notch_leg(GCode::SmoothPath &smooth_path, bool from_start, double leg_len_scaled, double depth_scaled,
                            const Vec2d &inward)
{
    if (smooth_path.empty() || leg_len_scaled <= 0)
        return;
    const double max_seg_len = leg_len_scaled * 0.15; // fine steps along the ramp
    // Points up to this arc distance belong to the leg. Coordinates are integers, so the arc
    // length to an inserted leg-end point may differ from leg_len_scaled by a unit or two.
    double leg_reach = leg_len_scaled + 4.0;

    // Points of the path in walk order from the seam, with their arc distance from it,
    // up to the first point past `until`.
    struct Stop
    {
        size_t elem;
        size_t idx;
        double dist;
    };
    auto collect = [&](double until)
    {
        std::vector<Stop> stops;
        double acc = 0;
        const Point *last = nullptr;
        auto push = [&](size_t e, size_t i)
        {
            const Point &p = smooth_path[e].path[i].point;
            if (last != nullptr)
                acc += (p - *last).cast<double>().norm();
            last = &p;
            stops.push_back({e, i, acc});
            return acc <= until;
        };
        bool go = true;
        if (from_start)
        {
            for (size_t e = 0; go && e < smooth_path.size(); ++e)
                for (size_t i = 0; go && i < smooth_path[e].path.size(); ++i)
                    go = push(e, i);
        }
        else
        {
            for (size_t e = smooth_path.size(); go && e-- > 0;)
                for (size_t i = smooth_path[e].path.size(); go && i-- > 0;)
                    go = push(e, i);
        }
        return stops;
    };

    // Split the segment the leg end falls in, so the ramp ends exactly there.
    {
        std::vector<Stop> stops = collect(leg_len_scaled);
        if (stops.size() < 2)
            return;
        const Stop &beyond = stops.back();
        if (beyond.dist > leg_len_scaled)
        {
            const Stop &before = stops[stops.size() - 2];
            // A junction step has zero length, so the crossing lies inside one element.
            if (before.elem == beyond.elem)
            {
                auto &path = smooth_path[beyond.elem].path;
                const size_t hi = std::max(before.idx, beyond.idx);
                const double frac = (leg_len_scaled - before.dist) / (beyond.dist - before.dist);
                if (frac > 0.001 && frac < 0.999)
                {
                    Geometry::ArcWelder::Segment s;
                    s.point = path[before.idx].point +
                              ((path[beyond.idx].point - path[before.idx].point).cast<double>() * frac).cast<coord_t>();
                    s.radius = 0;
                    // The split segment's attributes live on its end point in path order
                    s.e_fraction = path[hi].e_fraction;
                    s.height_fraction = path[hi].height_fraction;
                    path.insert(path.begin() + hi, s);
                }
                else if (frac >= 0.999)
                    leg_reach = beyond.dist + 1.0; // the existing point is the leg end
            }
            else
                DBG_COUNT("SEAM_NOTCH_LEG_JUNCTION_GAP");
        }
        else
            DBG_COUNT("SEAM_NOTCH_LEG_SHORT"); // the path ran out before the leg length
    }

    // Straighten the arcs inside the leg and subdivide it, element by element.
    {
        std::vector<Stop> stops = collect(leg_reach);
        size_t k = stops.size() - 1;
        if (stops[k].dist > leg_reach)
            --k; // the first point past the leg end
        if (k == 0)
        {
            DBG_COUNT("SEAM_NOTCH_LEG_EMPTY"); // no point of the path lies within the leg
            return;
        }
        Stop leg_end = stops[k];
        if (leg_end.elem != stops.front().elem)
            DBG_COUNT("SEAM_NOTCH_LEG_ACROSS_ELEMENTS");
        // Segments inside the leg end (in path order) at stops[1..k] walking forward and at
        // stops[0..k-1] walking backward; a segment's radius is stored on its end point.
        const size_t lin_from = from_start ? 1 : 0;
        const size_t lin_to = from_start ? k : k - 1;
        for (size_t j = lin_from; j <= lin_to && j < stops.size(); ++j)
            if (stops[j].idx >= 1)
                smooth_path[stops[j].elem].path[stops[j].idx].radius = 0;
        if (from_start)
        {
            for (size_t e = stops.front().elem; e <= leg_end.elem; ++e)
            {
                auto &path = smooth_path[e].path;
                const size_t end_idx = (e == leg_end.elem) ? leg_end.idx + 1 : path.size();
                const size_t inserted = subdivide_smooth_path_region(path, 1, end_idx, max_seg_len);
                if (e == leg_end.elem)
                    leg_end.idx += inserted;
            }
        }
        else
        {
            for (size_t e = leg_end.elem; e <= stops.front().elem; ++e)
            {
                auto &path = smooth_path[e].path;
                const size_t start_idx = (e == leg_end.elem) ? leg_end.idx + 1 : 1;
                subdivide_smooth_path_region(path, start_idx, path.size(), max_seg_len);
            }
        }
    }

    // Offset every point of the leg by its distance from the seam. Distances come from the
    // unmodified points, and both copies of a junction point get the same offset.
    {
        const std::vector<Stop> stops = collect(leg_reach);
        for (const Stop &s : stops)
        {
            if (s.dist > leg_reach)
                break;
            const double t = std::min(1.0, s.dist / leg_len_scaled);
            const double offset = depth_scaled * (1.0 - t);
            smooth_path[s.elem].path[s.idx].point += (inward * offset).cast<coord_t>();
        }
    }
}

// Apply V-notch offset to the start and end of an external perimeter's SmoothPath.
// half_width_scaled: the length of one V leg along the path in scaled coordinates
// depth_scaled: maximum inward offset in scaled coordinates
// inward: unit vector pointing toward part interior
static void apply_notch_to_external(GCode::SmoothPath &smooth_path, double half_width_scaled, double depth_scaled,
                                    const Vec2d &inward, SeamNotchType notch_type)
{
    if (smooth_path.empty() || inward.squaredNorm() < 1e-10)
        return;

    // Tuck cuts only the end inward, Nip only the start
    if (notch_type != sntTuck)
        apply_notch_leg(smooth_path, true, half_width_scaled, depth_scaled, inward);
    if (notch_type != sntNip)
        apply_notch_leg(smooth_path, false, half_width_scaled, depth_scaled, inward);
}

// Extend the end of a smooth path by adding a point past the last point
// in the direction of the last segment.
static void extend_path_end(GCode::SmoothPath &smooth_path, double extension_scaled)
{
    if (smooth_path.empty() || extension_scaled <= 0)
        return;
    auto &last_path = smooth_path.back().path;
    if (last_path.size() < 2)
        return;
    Vec2d dir = (last_path.back().point - last_path[last_path.size() - 2].point).cast<double>();
    if (dir.squaredNorm() < 1e-10)
        return;
    dir.normalize();
    Geometry::ArcWelder::Segment s = last_path.back();
    s.point += (dir * extension_scaled).cast<coord_t>();
    s.radius = 0;
    last_path.push_back(s);
}

// Extend the start of a smooth path by adding a point before the first point
// in the reverse direction of the first segment.
static void extend_path_start(GCode::SmoothPath &smooth_path, double extension_scaled)
{
    if (smooth_path.empty() || extension_scaled <= 0)
        return;
    auto &first_path = smooth_path.front().path;
    if (first_path.size() < 2)
        return;
    Vec2d dir = (first_path[0].point - first_path[1].point).cast<double>();
    if (dir.squaredNorm() < 1e-10)
        return;
    dir.normalize();
    Geometry::ArcWelder::Segment s = first_path[0];
    s.point += (dir * extension_scaled).cast<coord_t>();
    s.radius = 0;
    first_path.insert(first_path.begin(), s);
}

// Adjust a smooth path endpoint: positive = clip, negative = extend.
static void adjust_path_end(GCode::SmoothPath &smooth_path, double adjustment_scaled)
{
    if (adjustment_scaled > 0)
    {
        const double min_threshold = scaled<double>(GCode::ExtrusionOrder::min_gcode_segment_length);
        clip_end(smooth_path, adjustment_scaled, min_threshold);
    }
    else if (adjustment_scaled < 0)
    {
        extend_path_end(smooth_path, -adjustment_scaled);
    }
}

// Adjust a smooth path start point: positive = clip, negative = extend.
static void adjust_path_start(GCode::SmoothPath &smooth_path, double adjustment_scaled)
{
    if (adjustment_scaled > 0)
    {
        const double min_threshold = scaled<double>(GCode::ExtrusionOrder::min_gcode_segment_length);
        GCode::reverse(smooth_path);
        clip_end(smooth_path, adjustment_scaled, min_threshold);
        GCode::reverse(smooth_path);
    }
    else if (adjustment_scaled < 0)
    {
        extend_path_start(smooth_path, -adjustment_scaled);
    }
}

// Trim or extend the first inner perimeter at the notch location.
// Positive values clip, negative values extend the path.
static void apply_notch_to_inner(GCode::SmoothPath &smooth_path, double start_adjust_scaled, double end_adjust_scaled)
{
    if (smooth_path.empty())
        return;

    adjust_path_end(smooth_path, end_adjust_scaled);
    adjust_path_start(smooth_path, start_adjust_scaled);
}

// Width of the bead at a loop's seam: the first element of its seam-ordered path, or the last (the
// other side of the seam) when the first is an overhang piece and the last is not, since an overhang
// piece carries the bridge flow's width rather than the wall's. 0 when the path carries none.
static double seam_bead_width(const GCode::SmoothPath &smooth_path, bool &other_side)
{
    other_side = false;
    const GCode::SmoothPathElement *first = nullptr;
    const GCode::SmoothPathElement *last = nullptr;
    for (const GCode::SmoothPathElement &elem : smooth_path)
        if (!elem.path.empty())
        {
            if (first == nullptr)
                first = &elem;
            last = &elem;
        }
    if (first == nullptr)
        return 0.;
    if (first->path_attributes.role.is_bridge() && !last->path_attributes.role.is_bridge() &&
        last->path_attributes.width > 0.f)
    {
        other_side = true;
        return last->path_attributes.width;
    }
    return first->path_attributes.width;
}

// Width of the bead at a loop's seam, the fallback when the path carries none. `side` names the loop
// on the debug lines.
static double seam_notch_seam_width(const GCode::ExtrusionOrder::Perimeter &perim, double fallback, const char *side,
                                    double print_z)
{
    const Point seam = (!perim.smooth_path.empty() && !perim.smooth_path.front().path.empty())
                           ? perim.smooth_path.front().path.front().point
                           : Point(0, 0);
    bool other_side = false;
    const double width = seam_bead_width(perim.smooth_path, other_side);
    if (other_side)
    {
        DBG_COUNT("SEAM_NOTCH_WIDTH_OTHER_SIDE");
        dbg_log(DBG_PERIMETERS, print_z, "PERIM", "SEAM_NOTCH_WIDTH_OTHER_SIDE side=%s at=(%.3f,%.3f) used=%.3f", side,
                unscale<double>(seam.x()), unscale<double>(seam.y()), width);
    }
    if (width > 0)
        return width;
    DBG_COUNT("SEAM_NOTCH_WIDTH_FALLBACK");
    dbg_log(DBG_PERIMETERS, print_z, "PERIM", "SEAM_NOTCH_WIDTH_FALLBACK side=%s at=(%.3f,%.3f) used=%.3f", side,
            unscale<double>(seam.x()), unscale<double>(seam.y()), fallback);
    return fallback;
}

// Width that sizes an external's notch: the bead at its seam, the first nozzle's diameter when the
// path carries none. Read once per external, before any path is changed.
static double seam_notch_ext_width(const GCode::ExtrusionOrder::Perimeter &ext_perim, const FullPrintConfig &config,
                                   double print_z)
{
    return seam_notch_seam_width(ext_perim, config.nozzle_diameter.get_at(0), "outer", print_z);
}

// Whether an external perimeter gets no notch: its seam sits on a corner sharp enough to hide it,
// or the loop is too short to cut. Decided before any inner perimeter is touched, so a skipped
// notch never leaves a gap behind it.
static bool seam_notch_skipped(const GCode::ExtrusionOrder::Perimeter &ext_perim, double ext_width,
                               const FullPrintConfig &config, double print_z)
{
    const Point ext_seam = (!ext_perim.smooth_path.empty() && !ext_perim.smooth_path.front().path.empty())
                               ? ext_perim.smooth_path.front().path.front().point
                               : Point(0, 0);

    // The end directions at the seam are chords over at least a tenth of the width: long enough
    // to step over the micron-scale jog the seam projection can leave at a vertex, short enough
    // to keep reading the first real segment on either side.
    const double dir_min_len = scale_(0.1 * ext_width);

    // Check corner sharpness at the seam: sharp corners naturally hide seams. The travel
    // directions arriving at and leaving the seam are the same ones
    // compute_seam_inward_direction() uses. Their dot product is cos(deviation_from_straight);
    // skip the notch when the corner is sharper than the configured threshold.
    const double corner_threshold_deg = config.seam_notch_angle.value;
    if (corner_threshold_deg > 0)
    {
        const Vec2d dir_start = seam_end_direction(ext_perim.smooth_path, true, dir_min_len);
        const Vec2d dir_end = seam_end_direction(ext_perim.smooth_path, false, dir_min_len);
        if (dir_start.squaredNorm() > 1e-10 && dir_end.squaredNorm() > 1e-10)
        {
            const double cos_deviation = dir_start.dot(dir_end);
            const double cos_threshold = std::cos(corner_threshold_deg * M_PI / 180.0);
            if (cos_deviation < cos_threshold)
            {
                DBG_COUNT("SEAM_NOTCH_SKIP_CORNER");
                dbg_log(DBG_PERIMETERS, print_z, "PERIM",
                        "SEAM_NOTCH_SKIP reason=corner ext=(%.3f,%.3f) turn=%.1fdeg ew=%.3f",
                        unscale<double>(ext_seam.x()), unscale<double>(ext_seam.y()),
                        std::acos(std::clamp(cos_deviation, -1.0, 1.0)) * 180.0 / M_PI, ext_width);
                return true;
            }
        }
    }

    // Do not notch tiny features: the loop must be at least three notch widths long.
    const double notch_width_mm = config.seam_notch_width.value * ext_width;
    const double min_loop_length = scale_(notch_width_mm * 3.0);
    double ext_loop_len = 0;
    for (const auto &elem : ext_perim.smooth_path)
        for (size_t i = 1; i < elem.path.size(); ++i)
            ext_loop_len += (elem.path[i].point - elem.path[i - 1].point).cast<double>().norm();
    if (ext_loop_len < min_loop_length)
    {
        DBG_COUNT("SEAM_NOTCH_SKIP_SHORT");
        dbg_log(DBG_PERIMETERS, print_z, "PERIM",
                "SEAM_NOTCH_SKIP reason=short ext=(%.3f,%.3f) len=%.3fmm min=%.3fmm ew=%.3f",
                unscale<double>(ext_seam.x()), unscale<double>(ext_seam.y()), unscale<double>(ext_loop_len),
                unscale<double>(min_loop_length), ext_width);
        return true;
    }
    return false;
}

// Apply seam notch to a single (external, inner) perimeter pair; seam_notch_skipped() has passed.
// Modifies the external perimeter and optionally the first inner perimeter in-place: the inner is
// trimmed at its own ends, so it must be the wall whose seam sits behind the notch. Pass
// inner_perim = nullptr to only notch the external (the inner is split behind the notch instead).
// ext_width is the bead at the external's seam; inner_width the bead at the inner's seam, read only
// with an inner. arrival_extra_scaled is how much farther the inner is cut back on the side of the
// external's arrival tip (see apply_seam_notch).
static void apply_seam_notch_pair(GCode::ExtrusionOrder::Perimeter &ext_perim,
                                  GCode::ExtrusionOrder::Perimeter *inner_perim, double ext_width, double inner_width,
                                  double arrival_extra_scaled, const FullPrintConfig &config, int layer_index)
{
    const double dir_min_len = scale_(0.1 * ext_width);
    // The external's forward direction at its seam, read before the V reshapes the path
    const Vec2d ext_fwd = seam_end_direction(ext_perim.smooth_path, true, dir_min_len);

    // Notch width is a multiple of external perimeter extrusion width and spans the whole V
    // across both sides of the seam, so one leg is half of it (Nip or Tuck cut one leg only)
    const double notch_width_mm = config.seam_notch_width.value * ext_width;
    const double leg_mm = notch_width_mm / 2.0;
    const double half_width_scaled = scale_(leg_mm);

    // The center-to-center spacing between ext and first inner is approximately ext_width
    // (since perimeters are offset by their spacing which is close to width).
    // Use 90% of ext_width as depth to avoid pushing all the way to the inner perimeter.
    const double depth_scaled = scale_(ext_width * 0.9);

    // Compute inward direction from the external perimeter's seam geometry
    Vec2d inward = compute_seam_inward_direction(ext_perim.smooth_path, ext_perim.reversed, dir_min_len);
    if (inward.squaredNorm() < 0.5) // degenerate, no direction to cut along
    {
        DBG_COUNT("SEAM_NOTCH_DIR_DEGENERATE");
        return;
    }

    // Resolve alternating mode to Nip or Tuck based on layer parity
    SeamNotchType notch_type = config.seam_type.value;
    if (notch_type == sntAlternating)
        notch_type = (layer_index % 2 == 0) ? sntNip : sntTuck;

    // Apply V-notch to external perimeter
    apply_notch_to_external(ext_perim.smooth_path, half_width_scaled, depth_scaled, inward, notch_type);

    // For asymmetric modes, adjust the external perimeter's non-notched endpoint.
    // At narrow notch widths, clip to prevent bead overlap. At wider widths, extend
    // toward the notch to close the gap. Scales linearly with notch width.
    if (notch_type == sntNip || notch_type == sntTuck)
    {
        const double ext_adjust = scale_(ext_width * (1.0 - 0.5 * config.seam_notch_width.value));
        if (notch_type == sntNip)
            adjust_path_end(ext_perim.smooth_path, ext_adjust);
        else
            adjust_path_start(ext_perim.smooth_path, ext_adjust);
    }

    // Trim the first inner perimeter where the V-leg crosses it.
    // Find the intersection of the V-leg centerline with the inner perimeter centerline
    // (using overlap-adjusted spacing), then back off by half the inner bead width so the
    // bead edge sits at the intersection. Scale the trim linearly with the notch width
    // setting so wider V-notches produce proportionally larger inner perimeter gaps.
    if (inner_perim != nullptr)
    {
        const double notch_depth = ext_width * 0.9;

        // Resolve external_perimeter_overlap to absolute mm (PreciseWalls formula)
        double overlap_mm;
        if (config.external_perimeter_overlap.percent)
            overlap_mm = config.layer_height.value *
                         (std::min(config.external_perimeter_overlap.value, 100.0) * 2.0 / 100.0);
        else
            overlap_mm = std::min(config.external_perimeter_overlap.value, ext_width);

        // Center-to-center spacing between ext and inner perimeters (accounts for overlap)
        const double spacing = ext_width - overlap_mm;

        // V-leg centerline depth at along-wall distance x from seam: depth * (1 - x/hw)
        // Inner perimeter centerline is at 'spacing' from ext centerline.
        // Intersection: depth * (1 - x/hw) = spacing gives x = hw * (1 - spacing/depth)
        const double x_int = (notch_depth > spacing && leg_mm > 0) ? leg_mm * (1.0 - spacing / notch_depth) : 0.0;

        // Back off by inner_width/2 so the bead edge sits at the intersection.
        // Scale trim with notch width: wider V = larger valley = bigger gap needed.
        // Linear ramp: at 1x trim ~ inner_width/2, growing with the width setting.
        const double base_trim = x_int + inner_width / 2.0;
        const double notch_trim_mm = std::max(0.0, base_trim * (0.65 + 0.35 * config.seam_notch_width.value));
        const double notch_trim_scaled = scale_(notch_trim_mm);

        // For asymmetric modes, clip the non-notched side by half the inner bead width
        // so the bead edge sits at the seam point, preventing overlap.
        const double inner_non_notch_clip = scale_(inner_width / 2.0);

        // Notched side: full trim (identical to Nip/Tuck). Non-notched side: half-bead clip.
        double start_adjust = notch_trim_scaled;
        double end_adjust = notch_trim_scaled;
        if (notch_type == sntNip)
            end_adjust = inner_non_notch_clip; // End is non-notched side
        else if (notch_type == sntTuck)
            start_adjust = inner_non_notch_clip; // Start is non-notched side

        // The end of the inner that faces the external's arrival tip: its own end when the two loops
        // run the same way, its start when they run against each other
        if (arrival_extra_scaled > 0)
        {
            const Vec2d inner_fwd = seam_end_direction(inner_perim->smooth_path, true, scale_(0.1 * inner_width));
            if (ext_fwd.squaredNorm() > 0.5 && inner_fwd.squaredNorm() > 0.5 && inner_fwd.dot(ext_fwd) < 0)
                start_adjust += arrival_extra_scaled;
            else
                end_adjust += arrival_extra_scaled;
        }

        apply_notch_to_inner(inner_perim->smooth_path, start_adjust, end_adjust);
    }
}

// Compute the notch trim distance for the inner perimeter gap (in scaled units).
// This is the distance to clip from each side of the split to create the gap.
static double compute_inner_notch_trim(const FullPrintConfig &config, double ext_width, double inner_width)
{
    // One V leg is half the configured notch width
    const double leg_mm = config.seam_notch_width.value * ext_width / 2.0;
    const double notch_depth = ext_width * 0.9;

    double overlap_mm;
    if (config.external_perimeter_overlap.percent)
        overlap_mm = config.layer_height.value *
                     (std::min(config.external_perimeter_overlap.value, 100.0) * 2.0 / 100.0);
    else
        overlap_mm = std::min(config.external_perimeter_overlap.value, ext_width);

    const double spacing = ext_width - overlap_mm;
    const double x_int = (notch_depth > spacing && leg_mm > 0) ? leg_mm * (1.0 - spacing / notch_depth) : 0.0;

    const double base_trim = x_int + inner_width / 2.0;
    const double notch_trim_mm = std::max(0.0, base_trim * (0.65 + 0.35 * config.seam_notch_width.value));
    return scale_(notch_trim_mm);
}

// Split a smooth path at the point closest to 'target', returning the second half.
// The first half remains in 'smooth_path'. The second half is returned.
// trim_first_end: distance to clip from end of first half (at split gap).
// trim_second_start: distance to clip from start of second half (at split gap).
// inner_fwd (out): path forward direction at the split point (for V-leg side detection).
static GCode::SmoothPath split_smooth_path_near_point(GCode::SmoothPath &smooth_path, const Point &target,
                                                      double trim_first_end, double trim_second_start, Vec2d &inner_fwd)
{
    GCode::SmoothPath second_half;
    inner_fwd = Vec2d::Zero();
    if (smooth_path.empty())
        return second_half;

    // Find the closest point on the path to the target
    size_t best_elem = 0;
    size_t best_seg = 0;
    double best_dist_sq = std::numeric_limits<double>::max();
    Point best_point = Point(0, 0);

    for (size_t ei = 0; ei < smooth_path.size(); ++ei)
    {
        const auto &path = smooth_path[ei].path;
        for (size_t si = 1; si < path.size(); ++si)
        {
            Vec2d a = path[si - 1].point.cast<double>();
            Vec2d b = path[si].point.cast<double>();
            Vec2d ab = b - a;
            double len_sq = ab.squaredNorm();

            double t = 0;
            if (len_sq > 1e-10)
                t = std::clamp((target.cast<double>() - a).dot(ab) / len_sq, 0.0, 1.0);

            Vec2d closest = a + ab * t;
            double dist_sq = (target.cast<double>() - closest).squaredNorm();
            if (dist_sq < best_dist_sq)
            {
                best_dist_sq = dist_sq;
                best_elem = ei;
                best_seg = si;
                best_point = (a + ab * t).cast<coord_t>();
            }
        }
    }

    // No valid segment found (degenerate path with only single-point elements)
    if (best_dist_sq == std::numeric_limits<double>::max())
        return second_half;

    // Record the path forward direction at the split point
    {
        const auto &path = smooth_path[best_elem].path;
        Vec2d seg_dir = (path[best_seg].point - path[best_seg - 1].point).cast<double>();
        if (seg_dir.squaredNorm() > 1e-10)
            inner_fwd = seg_dir.normalized();
    }

    // Build the split point segment
    Geometry::ArcWelder::Segment split_seg;
    split_seg.point = best_point;
    split_seg.radius = 0; // linearize at split
    split_seg.e_fraction = smooth_path[best_elem].path[best_seg].e_fraction;
    split_seg.height_fraction = smooth_path[best_elem].path[best_seg].height_fraction;

    // Build second half: split point + remainder of best_elem + all subsequent elements
    {
        GCode::SmoothPathElement first_elem;
        first_elem.path_attributes = smooth_path[best_elem].path_attributes;
        first_elem.path.push_back(split_seg);
        for (size_t si = best_seg; si < smooth_path[best_elem].path.size(); ++si)
            first_elem.path.push_back(smooth_path[best_elem].path[si]);
        second_half.push_back(std::move(first_elem));
    }
    for (size_t ei = best_elem + 1; ei < smooth_path.size(); ++ei)
        second_half.push_back(smooth_path[ei]);

    // Truncate first half: keep elements up to best_elem, trim at split point
    smooth_path.resize(best_elem + 1);
    auto &last_path = smooth_path[best_elem].path;
    last_path.resize(best_seg);
    last_path.push_back(split_seg);

    // Apply asymmetric trim to the gap
    const double min_threshold = scaled<double>(GCode::ExtrusionOrder::min_gcode_segment_length);
    if (trim_first_end > 0)
        clip_end(smooth_path, trim_first_end, min_threshold);
    if (trim_second_start > 0)
    {
        GCode::reverse(second_half);
        clip_end(second_half, trim_second_start, min_threshold);
        GCode::reverse(second_half);
    }

    return second_half;
}

// Distance from a point to the nearest point of a smooth path, with that point. Arcs count as
// their chords. Infinite for a path without a segment.
static double distance_to_smooth_path(const GCode::SmoothPath &smooth_path, const Point &target, Point &nearest)
{
    double best_dist_sq = std::numeric_limits<double>::max();
    for (const auto &elem : smooth_path)
        for (size_t si = 1; si < elem.path.size(); ++si)
        {
            const Vec2d a = elem.path[si - 1].point.cast<double>();
            const Vec2d ab = elem.path[si].point.cast<double>() - a;
            const double len_sq = ab.squaredNorm();
            const double t = len_sq > 1e-10 ? std::clamp((target.cast<double>() - a).dot(ab) / len_sq, 0.0, 1.0) : 0.0;
            const Vec2d closest = a + ab * t;
            const double dist_sq = (target.cast<double>() - closest).squaredNorm();
            if (dist_sq < best_dist_sq)
            {
                best_dist_sq = dist_sq;
                nearest = closest.cast<coord_t>();
            }
        }
    return best_dist_sq == std::numeric_limits<double>::max() ? std::numeric_limits<double>::infinity()
                                                              : std::sqrt(best_dist_sq);
}

// How an inner perimeter piece was cut behind a notch.
enum class InnerCut
{
    too_short,      // the piece is shorter than three external widths: left whole
    restarted,      // the loop now runs from one side of the gap round to the other
    split,          // the piece keeps its first half, the second half went to new_perimeters
    restart_refused // a restart was unsafe (the reason says why): split instead
};

// Width of the inner bead where a notch cuts it: the element of the path nearest the target, the
// fallback when that element carries none.
static double seam_notch_cut_width(const GCode::SmoothPath &smooth_path, const Point &target, double fallback,
                                   double print_z)
{
    double width = 0.;
    double best_dist_sq = std::numeric_limits<double>::max();
    for (const GCode::SmoothPathElement &elem : smooth_path)
        for (size_t si = 1; si < elem.path.size(); ++si)
        {
            const Vec2d a = elem.path[si - 1].point.cast<double>();
            const Vec2d ab = elem.path[si].point.cast<double>() - a;
            const double len_sq = ab.squaredNorm();
            const double t = len_sq > 1e-10 ? std::clamp((target.cast<double>() - a).dot(ab) / len_sq, 0.0, 1.0) : 0.0;
            const double dist_sq = (target.cast<double>() - (a + ab * t)).squaredNorm();
            if (dist_sq < best_dist_sq)
            {
                best_dist_sq = dist_sq;
                width = elem.path_attributes.width;
            }
        }
    if (width > 0)
        return width;
    DBG_COUNT("SEAM_NOTCH_WIDTH_FALLBACK");
    dbg_log(DBG_PERIMETERS, print_z, "PERIM", "SEAM_NOTCH_WIDTH_FALLBACK side=cut at=(%.3f,%.3f) used=%.3f",
            unscale<double>(target.x()), unscale<double>(target.y()), fallback);
    return fallback;
}

// Why a loop's former seam cannot be closed by joining its halves, or nullptr when it can: the
// ends carry a scarf (height or flow below full), lie more than one inner bead apart, or overlap
// (a negative seam gap, the end already past the start).
static const char *seam_join_refusal(const GCode::SmoothPath &second_half, const GCode::SmoothPath &first_half,
                                     double inner_width)
{
    const Geometry::ArcWelder::Segment &end = second_half.back().path.back();
    const GCode::SmoothPathElement *first = nullptr;
    for (const GCode::SmoothPathElement &elem : first_half)
        if (!elem.path.empty())
        {
            first = &elem;
            break;
        }
    if (first == nullptr)
        return nullptr;
    const Geometry::ArcWelder::Segment &start = first->path.front();
    if (end.height_fraction != 1.f || end.e_fraction != 1.f || start.height_fraction != 1.f || start.e_fraction != 1.f)
        return "scarf";
    const Vec2d gap = (start.point - end.point).cast<double>();
    if (gap.norm() > scale_(inner_width))
        return "gap_wide";
    // A seam gap continues the direction the loop arrives at its end in; an overlap points back
    // against it. The arrival, not the departure from the start, because a seam on a hairpin
    // leaves in the opposite direction to the one it arrives in.
    const Vec2d arrival = seam_end_direction(second_half, false, scale_(0.1 * inner_width));
    if (gap.squaredNorm() > 0 && arrival.squaredNorm() > 0.5 && gap.dot(arrival) < 0)
        return "overlap";
    return nullptr;
}

// Cut an inner perimeter piece at the point nearest an external's V tip, leaving the notch gap with
// the Nip/Tuck trims on either side. A loop not cut yet (restart_loop) is restarted at the gap: one
// path running from one side of the gap round to the other, its former seam closed by a segment
// from its former end to its former start, so the gap is its only break. A piece already cut, or a
// loop whose seam cannot be closed safely, is split: it keeps the first half and the second half is
// appended to new_perimeters. ew is the bead at the external's seam, iw the inner bead at the cut, and
// seam_iw the inner bead at its own seam, which bounds the former seam a restart closes.
// arrival_extra_scaled is how much farther the inner is cut back on the side of the external's
// arrival tip (see apply_seam_notch).
static InnerCut cut_inner_behind_notch(GCode::ExtrusionOrder::Perimeter &ext, double ew,
                                       GCode::ExtrusionOrder::Perimeter &inner, double iw, double seam_iw,
                                       double arrival_extra_scaled, const FullPrintConfig &config, int layer_index,
                                       const Point &split_target, bool restart_loop,
                                       std::vector<GCode::ExtrusionOrder::Perimeter> &new_perimeters,
                                       const char *&refused_reason)
{
    const double min_split_len = scale_(ew * 3.0);
    if (!GCode::longer_than(inner.smooth_path, min_split_len))
        return InnerCut::too_short;

    // Compute asymmetric trim matching the normal notch behavior:
    // V-leg side gets notch_trim, non-V-leg side gets non_notch_clip.
    double notch_trim = compute_inner_notch_trim(config, ew, iw);
    double non_notch_clip = scale_(iw / 2.0);
    SeamNotchType snt = config.seam_type.value;
    if (snt == sntAlternating)
        snt = (layer_index % 2 == 0) ? sntNip : sntTuck;

    // Default: symmetric (both sides get notch_trim)
    double trim_first_end = notch_trim;
    double trim_second_start = notch_trim;

    // External forward direction at seam, read over a tenth of the width as the rest of the
    // notch reads it, so a micron-scale jog at the seam vertex cannot reverse it.
    const Vec2d ext_fwd = seam_end_direction(ext.smooth_path, true, scale_(0.1 * ew));

    // Inner path direction at the closest point to split_target
    Vec2d inner_dir = Vec2d::Zero();
    {
        double best_d2 = std::numeric_limits<double>::max();
        for (const auto &elem : inner.smooth_path)
            for (size_t si = 1; si < elem.path.size(); ++si)
            {
                Vec2d a = elem.path[si - 1].point.cast<double>();
                Vec2d b = elem.path[si].point.cast<double>();
                Vec2d ab = b - a;
                double l2 = ab.squaredNorm();
                double t = (l2 > 1e-10) ? std::clamp((split_target.cast<double>() - a).dot(ab) / l2, 0.0, 1.0) : 0.0;
                double d2 = (split_target.cast<double>() - (a + ab * t)).squaredNorm();
                if (d2 < best_d2)
                {
                    best_d2 = d2;
                    inner_dir = ab;
                }
            }
        if (inner_dir.squaredNorm() > 1e-10)
            inner_dir.normalize();
    }
    const bool directions_known = ext_fwd.squaredNorm() > 0.5 && inner_dir.squaredNorm() > 0.5;

    // For Nip/Tuck, determine which side of the split faces the V-leg
    // by comparing the external's seam direction with the inner's path direction.
    if ((snt == sntNip || snt == sntTuck) && directions_known)
    {
        // Nip: V-leg in ext_fwd direction. Tuck: V-leg in -ext_fwd direction.
        Vec2d vleg_dir = (snt == sntNip) ? ext_fwd : -ext_fwd;
        bool vleg_is_fwd = vleg_dir.dot(inner_dir) > 0;
        // Forward on inner = second half's start. Backward = first half's end.
        trim_first_end = vleg_is_fwd ? non_notch_clip : notch_trim;
        trim_second_start = vleg_is_fwd ? notch_trim : non_notch_clip;
    }

    // The external's arrival tip lies behind its seam (-ext_fwd): the side of the cut facing it is
    // cut back farther
    if (arrival_extra_scaled > 0 && directions_known)
    {
        if ((-ext_fwd).dot(inner_dir) > 0)
            trim_second_start += arrival_extra_scaled;
        else
            trim_first_end += arrival_extra_scaled;
    }

    Vec2d inner_fwd;
    GCode::SmoothPath second_half = split_smooth_path_near_point(inner.smooth_path, split_target, trim_first_end,
                                                                 trim_second_start, inner_fwd);

    const bool has_second_half{!second_half.empty() && !second_half.back().path.empty()};
    if (restart_loop && has_second_half)
    {
        refused_reason = seam_join_refusal(second_half, inner.smooth_path, seam_iw);
        if (refused_reason == nullptr)
        {
            // The second half runs from the gap to the loop's former end, the first half from its
            // former start back to the gap: joined, a segment from the former end to the former start
            // closes the former seam.
            const Geometry::ArcWelder::Segment end = second_half.back().path.back();
            for (GCode::SmoothPathElement &elem : inner.smooth_path)
                if (!elem.path.empty())
                {
                    // A seam gap shorter than the shortest G-code segment moves the former start onto
                    // the former end; a longer one gets a closing segment of its own.
                    const double min_segment = scaled<double>(GCode::ExtrusionOrder::min_gcode_segment_length);
                    if ((elem.path.front().point - end.point).cast<double>().norm() <= min_segment)
                    {
                        elem.path.front().point = end.point;
                    }
                    else
                    {
                        elem.path.front().radius = 0;
                        Geometry::ArcWelder::Segment join;
                        join.point = end.point;
                        elem.path.insert(elem.path.begin(), join);
                    }
                    break;
                }
            second_half.insert(second_half.end(), std::make_move_iterator(inner.smooth_path.begin()),
                               std::make_move_iterator(inner.smooth_path.end()));
            inner.smooth_path = std::move(second_half);
            inner.wipe_offset = 0;
            return InnerCut::restarted;
        }
    }

    // Clamp wipe_offset to prevent OOB after truncation
    if (inner.wipe_offset > inner.smooth_path.size())
        inner.wipe_offset = 0;

    // Add the second half of the split inner as a new perimeter
    if (!second_half.empty())
    {
        GCode::ExtrusionOrder::Perimeter new_perim;
        new_perim.smooth_path = std::move(second_half);
        new_perim.reversed = inner.reversed;
        new_perim.extrusion_entity = inner.extrusion_entity;
        new_perim.wipe_offset = 0;
        new_perimeters.push_back(std::move(new_perim));
    }
    return refused_reason != nullptr ? InnerCut::restart_refused : InnerCut::split;
}

// Main entry point: apply seam notch to all external perimeters in an island.
// Every external that gets a notch cuts the first regular inner perimeter (index 1) behind it: the
// inner whose path runs nearest the V's tip. The inner is trimmed at its own ends when its seam
// sits behind the notch, and split behind the notch otherwise, so the gap is always behind the V
// wherever that inner starts and ends. One inner behind several notches (a thin wall, or a loop
// between an outside and a hole) is trimmed by at most one of them and split by the rest.
// arrival_extra_mm: the external's seam gap clips its end before the V is cut, so its arrival tip sits
// that gap behind its departure tip; an inner trimmed at its own ends already leaves its own seam gap
// there, and every inner behind a notch is cut back on that side by how much the external's gap
// exceeds the internal one (0 when it does not).
static void apply_seam_notch(std::vector<GCode::ExtrusionOrder::Perimeter> &perimeters, const FullPrintConfig &config,
                             int layer_index, double print_z, double arrival_extra_mm)
{
    const double arrival_extra_scaled = scale_(arrival_extra_mm);
    using GCode::ExtrusionOrder::Perimeter;

    // Helper to get seam start point from a perimeter
    auto get_seam_point = [](const Perimeter &p) -> Point
    {
        if (!p.smooth_path.empty() && !p.smooth_path.front().path.empty())
            return p.smooth_path.front().path.front().point;
        return Point(0, 0);
    };

    // Collect external perimeters and their regular inner perimeters (index 1). Interlocking shells are
    // never notched: the only case with no regular inner is PWI single-wall, which is bypassed before
    // apply_seam_notch runs (see extrude_perimeters).
    std::vector<Perimeter *> ext_perims;
    std::vector<Perimeter *> inner_perims;

    for (auto &p : perimeters)
    {
        if (p.extrusion_entity == nullptr || p.smooth_path.empty())
            continue;

        const auto *loop = dynamic_cast<const ExtrusionLoop *>(p.extrusion_entity);
        if (loop == nullptr)
            continue;

        if (loop->role().is_external_perimeter())
        {
            ext_perims.push_back(&p);
        }
        else if (loop->role().is_perimeter() && !loop->role().has(ExtrusionRoleModifier::Interlocking) &&
                 !loop->paths.empty())
        {
            auto pi = loop->paths.front().attributes().perimeter_index;
            if (pi.has_value() && *pi == 1)
                inner_perims.push_back(&p);
        }
    }

    // Each external that gets a notch, its V tip (the seam pushed in by 0.9 of the external
    // width), how far behind the tip a wall may be (the widest bead of the external loop, so a
    // narrow first path of a width-split loop does not shorten it), the inner behind it and the
    // distance from that inner's seam to its point behind the tip, all read before any path is
    // changed.
    struct Notch
    {
        Perimeter *ext;
        double ew; // the bead at the external's seam, which sizes everything about this notch
        Point tip;
        double reach;
        Perimeter *inner;
        double seam_offset;
    };
    // An island with no regular inner loop (a single-wall region) gets no notch at all: there is no
    // wall for the V to tuck into.
    if (inner_perims.empty())
    {
        for (Perimeter *ext : ext_perims)
        {
            DBG_COUNT("SEAM_NOTCH_SKIP_NO_INNER");
            const Point seam = get_seam_point(*ext);
            dbg_log(DBG_PERIMETERS, print_z, "PERIM", "SEAM_NOTCH_SKIP reason=no_inner ext=(%.3f,%.3f)",
                    unscale<double>(seam.x()), unscale<double>(seam.y()));
        }
        return;
    }

    std::vector<Notch> notches;
    for (Perimeter *ext : ext_perims)
    {
        const double ew = seam_notch_ext_width(*ext, config, print_z);
        if (seam_notch_skipped(*ext, ew, config, print_z))
            continue;
        double reach_mm = ew;
        if (const auto *ext_loop = dynamic_cast<const ExtrusionLoop *>(ext->extrusion_entity))
            for (const ExtrusionPath &path : ext_loop->paths)
                reach_mm = std::max(reach_mm, double(path.width()));
        const double reach = scale_(reach_mm);
        const Point seam = get_seam_point(*ext);
        const Vec2d inward = compute_seam_inward_direction(ext->smooth_path, ext->reversed, scale_(0.1 * ew));
        if (inward.squaredNorm() < 0.5)
        {
            // No direction to cut along: the external is not notched (counted there) and no inner is cut.
            apply_seam_notch_pair(*ext, nullptr, ew, 0., 0., config, layer_index);
            continue;
        }
        const Point tip = seam + (inward * scale_(ew * 0.9)).cast<coord_t>();

        Perimeter *behind = nullptr;
        Point behind_point = tip;
        double behind_dist = std::numeric_limits<double>::infinity();
        for (Perimeter *inner : inner_perims)
        {
            Point nearest;
            const double dist = distance_to_smooth_path(inner->smooth_path, tip, nearest);
            if (dist < behind_dist)
            {
                behind_dist = dist;
                behind = inner;
                behind_point = nearest;
            }
        }
        if (behind == nullptr || behind_dist > reach)
        {
            DBG_COUNT("SEAM_NOTCH_NO_WALL_BEHIND");
            dbg_log(DBG_PERIMETERS, print_z, "PERIM",
                    "SEAM_NOTCH_NO_WALL_BEHIND ext=(%.3f,%.3f) nearest=%.3fmm reach=%.3fmm candidates=%zu ew=%.3f",
                    unscale<double>(seam.x()), unscale<double>(seam.y()), unscale<double>(behind_dist), reach_mm,
                    inner_perims.size(), ew);
            notches.push_back({ext, ew, tip, reach, nullptr, 0.});
            continue;
        }
        notches.push_back(
            {ext, ew, tip, reach, behind, (get_seam_point(*behind) - behind_point).cast<double>().norm()});
    }

    // Collect new perimeters for split inner halves (added after the loop to avoid
    // invalidating pointers into the perimeters vector).
    std::vector<Perimeter> new_perimeters;

    std::vector<bool> processed(notches.size(), false);
    for (size_t i = 0; i < notches.size(); ++i)
    {
        if (processed[i])
            continue;
        processed[i] = true;
        if (notches[i].inner == nullptr)
        {
            apply_seam_notch_pair(*notches[i].ext, nullptr, notches[i].ew, 0., 0., config, layer_index);
            continue;
        }

        // Every notch behind the same inner, in external order.
        Perimeter *inner = notches[i].inner;
        std::vector<size_t> group{i};
        for (size_t j = i + 1; j < notches.size(); ++j)
            if (!processed[j] && notches[j].inner == inner)
            {
                group.push_back(j);
                processed[j] = true;
            }

        // The bead at the inner's own seam, read before any notch changes the inner.
        const double seam_iw = seam_notch_seam_width(*inner, notches[i].ew, "inner", print_z);

        // The notch nearest the inner's seam, within one inner bead of it, trims the inner's ends.
        std::optional<size_t> trimmer;
        for (const size_t j : group)
            if (notches[j].seam_offset <= scale_(seam_iw) &&
                (!trimmer || notches[j].seam_offset < notches[*trimmer].seam_offset))
                trimmer = j;
        if (trimmer)
        {
            DBG_COUNT("SEAM_NOTCH_TRIM");
            const Point seam = get_seam_point(*notches[*trimmer].ext);
            dbg_log(DBG_PERIMETERS, print_z, "PERIM",
                    "SEAM_NOTCH_TRIM ext=(%.3f,%.3f) seam_offset=%.3fmm shared=%zu ew=%.3f iw=%.3f gap_extra=%.3f",
                    unscale<double>(seam.x()), unscale<double>(seam.y()),
                    unscale<double>(notches[*trimmer].seam_offset), group.size(), notches[*trimmer].ew, seam_iw,
                    arrival_extra_mm);
            apply_seam_notch_pair(*notches[*trimmer].ext, inner, notches[*trimmer].ew, seam_iw, arrival_extra_scaled,
                                  config, layer_index);
        }

        // Every other notch cuts the inner behind its V, on whichever piece of it runs nearest the
        // tip: the first cut of a loop nobody trimmed restarts it at the gap, every later one splits
        // a piece. Pieces are the inner itself (-1) and the halves split off it, as indices into
        // new_perimeters, which grows.
        std::vector<int> pieces{-1};
        auto piece_of = [&](int id) -> Perimeter &
        {
            return id < 0 ? *inner : new_perimeters[size_t(id)];
        };
        bool cut{trimmer.has_value()};
        for (const size_t j : group)
        {
            if (trimmer && j == *trimmer)
                continue;
            const Notch &notch = notches[j];
            const Point seam = get_seam_point(*notch.ext);
            // iw is the inner bead at the cut, 0 when nothing was cut.
            const auto log_cut = [&](const char *kind, const char *reason, double nearest, double iw)
            {
                dbg_log(DBG_PERIMETERS, print_z, "PERIM",
                        "SEAM_NOTCH_CUT kind=%s reason=%s ext=(%.3f,%.3f) seam_offset=%.3fmm nearest=%.3fmm shared=%zu "
                        "ew=%.3f iw=%.3f gap_extra=%.3f",
                        kind, reason, unscale<double>(seam.x()), unscale<double>(seam.y()),
                        unscale<double>(notch.seam_offset), unscale<double>(nearest), group.size(), notch.ew, iw,
                        arrival_extra_mm);
            };

            int best_piece = pieces.front();
            Point behind_point = notch.tip;
            double behind_dist = std::numeric_limits<double>::infinity();
            for (const int id : pieces)
            {
                Point nearest;
                const double dist = distance_to_smooth_path(piece_of(id).smooth_path, notch.tip, nearest);
                if (dist < behind_dist)
                {
                    behind_dist = dist;
                    best_piece = id;
                    behind_point = nearest;
                }
            }
            if (behind_dist > notch.reach)
            {
                // Earlier cuts left no piece of this inner behind this notch.
                DBG_COUNT("SEAM_NOTCH_CUT_OUT_OF_REACH");
                log_cut("none", "out_of_reach", behind_dist, 0.);
                apply_seam_notch_pair(*notch.ext, nullptr, notch.ew, 0., 0., config, layer_index);
                continue;
            }

            // A split appends one piece; room for it now keeps `piece`, which may live in
            // new_perimeters, valid through the cut.
            new_perimeters.reserve(new_perimeters.size() + 1);
            Perimeter &piece = piece_of(best_piece);
            if (cut && !piece.smooth_path.empty() && !piece.smooth_path.front().path.empty() &&
                !piece.smooth_path.back().path.empty())
            {
                // The point behind the tip is the piece's end itself: the tip faces a gap an earlier
                // cut made. A point inside the piece, however close to an end, is cut.
                const double at_end = scaled<double>(GCode::ExtrusionOrder::min_gcode_segment_length);
                const Point first = piece.smooth_path.front().path.front().point;
                const Point last = piece.smooth_path.back().path.back().point;
                if (std::min((first - behind_point).cast<double>().norm(),
                             (last - behind_point).cast<double>().norm()) <= at_end)
                {
                    // An earlier cut already left a gap behind this notch.
                    DBG_COUNT("SEAM_NOTCH_GAP_EXISTS");
                    log_cut("none", "gap_exists", behind_dist, 0.);
                    apply_seam_notch_pair(*notch.ext, nullptr, notch.ew, 0., 0., config, layer_index);
                    continue;
                }
            }

            const size_t pieces_before = new_perimeters.size();
            const char *refused_reason = nullptr;
            const double iw = seam_notch_cut_width(piece.smooth_path, notch.tip, notch.ew, print_z);
            switch (cut_inner_behind_notch(*notch.ext, notch.ew, piece, iw, seam_iw, arrival_extra_scaled, config,
                                           layer_index, notch.tip, !cut && best_piece < 0, new_perimeters,
                                           refused_reason))
            {
            case InnerCut::too_short:
                DBG_COUNT("SEAM_NOTCH_CUT_TOO_SHORT");
                log_cut("none", "too_short", behind_dist, 0.);
                break;
            case InnerCut::restarted:
                DBG_COUNT("SEAM_NOTCH_RESTART");
                log_cut("restart", "none", behind_dist, iw);
                cut = true;
                break;
            case InnerCut::split:
                DBG_COUNT("SEAM_NOTCH_SPLIT");
                log_cut("split", "none", behind_dist, iw);
                cut = true;
                break;
            case InnerCut::restart_refused:
                DBG_COUNT("SEAM_NOTCH_RESTART_REFUSED");
                log_cut("split", refused_reason, behind_dist, iw);
                cut = true;
                break;
            }
            if (new_perimeters.size() > pieces_before)
                pieces.push_back(int(new_perimeters.size() - 1));
            apply_seam_notch_pair(*notch.ext, nullptr, notch.ew, 0., 0., config, layer_index);
        }
    }

    // Append split inner perimeter halves
    for (auto &p : new_perimeters)
        perimeters.push_back(std::move(p));
}

std::string GCodeGenerator::extrude_perimeters(const PrintRegion &region,
                                               std::vector<GCode::ExtrusionOrder::Perimeter> &perimeters,
                                               const InstanceToPrint &print_instance)
{
    if (!perimeters.empty())
    {
        m_config.apply(region.config());
    }

    // Nip/tuck needs >=2 regular walls so the external has an adjacent inner to notch. Two configs
    // leave a single regular wall and so bypass it: perimeters==1 (the perimeters.value > 1 check below) and
    // PWI reducing the regular walls to one (interlock_perimeters_enabled && interlock_regular_perimeters==1).
    const bool pwi_single_wall = m_config.interlock_perimeters_enabled.value &&
                                 m_config.interlock_regular_perimeters.value == 1;

    // Apply the seam notch if a non-Regular seam type is selected, there are multiple perimeters, not in
    // spiral vase mode, and not a PWI single-wall region.
    if (m_config.seam_type.value != sntRegular && m_config.perimeters.value > 1 && !m_config.spiral_vase &&
        !perimeters.empty() && !pwi_single_wall)
    {
        // The two seam gaps the loops were clipped with, by the precedence the clipping used
        double arrival_extra_mm = 0.;
        if (m_enable_loop_clipping)
        {
            const PrintObject &object = print_instance.print_object;
            const unsigned extruder_id = m_writer.extruder() != nullptr ? m_writer.extruder()->id() : 0;
            const PrintObjectConfig &project = object.print()->default_object_config();
            const ModelConfig *object_own = &object.model_object()->config;
            arrival_extra_mm = std::max(0.,
                                        seam_gap_distance_value(m_config, object_own, project, extruder_id, true) -
                                            seam_gap_distance_value(m_config, object_own, project, extruder_id, false));
        }
        apply_seam_notch(perimeters, m_config, m_layer_index, m_layer != nullptr ? m_layer->print_z : 0.,
                         arrival_extra_mm);
    }

    std::string gcode{};

    for (const GCode::ExtrusionOrder::Perimeter &perimeter : perimeters)
    {
        // The seam notch can clip a wall to nothing. It then prints nothing and its speed is never used.
        const bool path_empty = perimeter.smooth_path.empty();
        if (path_empty)
            DBG_COUNT("SEAM_NOTCH_WALL_EMPTIED");

        double speed{-1};
        // Apply the small perimeter speed.
        // Interlocking perimeters need to calculate their speed dynamically based on flow,
        // so we must pass speed=-1 to let _extrude() calculate it from the role.
        bool is_interlocking = !perimeter.smooth_path.empty() && !perimeter.smooth_path.front().path.empty() &&
                               perimeter.smooth_path.front().path_attributes.role ==
                                   ExtrusionRole::InterlockingPerimeter;

        // A loop no longer than the circumference of the configured diameter is a small perimeter.
        const double small_perimeter_length = scale_(m_config.small_perimeter_diameter.value) * PI;
        if (!is_interlocking && perimeter.extrusion_entity->length() <= small_perimeter_length)
        {
            double base_speed;
            // An empty path has no flow to read the auto speed from.
            if (m_config.auto_speed.value && !path_empty)
            {
                int ext_id = m_writer.extruder()->id();
                double vol = region_max_volumetric_flow(m_config, ext_id);
                double mm3 = perimeter.smooth_path.front().path_attributes.mm3_per_mm;
                double max_speed = effective_max_print_speed(m_config, ext_id);
                base_speed = (vol > 0) ? std::min(vol / mm3, max_speed) : max_speed;
            }
            else
            {
                base_speed = perimeter.extrusion_entity->role().is_external_perimeter()
                                 ? m_config.external_perimeter_speed.get_abs_value(m_config.perimeter_speed)
                                 : m_config.perimeter_speed;
            }
            speed = m_config.small_perimeter_speed.get_abs_value(base_speed);
        }
        // Split inner perimeters share the original loop's extrusion_entity but aren't loops.
        // Validate wipe_offset against actual path size to avoid OOB.
        const bool is_valid_loop = perimeter.extrusion_entity->is_loop() &&
                                   perimeter.wipe_offset <= perimeter.smooth_path.size();
        const std::size_t safe_wipe_offset = is_valid_loop ? perimeter.wipe_offset : 0;
        gcode += this->extrude_smooth_path(perimeter.smooth_path, is_valid_loop, comment_perimeter, speed,
                                           safe_wipe_offset);
        this->m_travel_obstacle_tracker.mark_extruded(perimeter.extrusion_entity,
                                                      print_instance.object_layer_to_print_id,
                                                      print_instance.instance_id);

        const bool is_extruding{!perimeter.smooth_path.empty() && !perimeter.smooth_path.front().path.empty() &&
                                perimeter.smooth_path.front().path.front().e_fraction > 0};

        if (!m_wipe.enabled() && perimeter.extrusion_entity->role().is_external_perimeter() && m_layer != nullptr &&
            m_config.perimeters.value > 1 && is_extruding)
        {
            // Only wipe inside if the wipe along the perimeter is disabled.
            // Make a little move inwards before leaving loop.
            if (std::optional<Point> pt = wipe_hide_seam(perimeter.smooth_path, perimeter.reversed,
                                                         scale_(EXTRUDER_CONFIG(nozzle_diameter)));
                pt)
            {
                // Generate the seam hiding travel move.
                gcode += m_writer.travel_to_xy(this->point_to_gcode(*pt), "move inwards before travel");
                this->last_position = *pt;
            }
        }
    }
    return gcode;
};

std::string GCodeGenerator::extrude_support(const std::vector<GCode::ExtrusionOrder::SupportPath> &support_extrusions)
{
    static constexpr const auto support_label = "support material"sv;
    static constexpr const auto support_interface_label = "support material interface"sv;

    this->use_project_flow_ratio();
    std::string gcode;
    if (!support_extrusions.empty())
    {
        const double support_speed = m_config.support_material_speed.value;
        const double support_interface_speed = m_config.support_material_interface_speed.get_abs_value(
            m_config.support_material_speed.value);
        for (const GCode::ExtrusionOrder::SupportPath &path : support_extrusions)
        {
            const auto label = path.is_interface ? support_interface_label : support_label;
            const double speed = path.is_interface ? support_interface_speed : support_speed;
            gcode += this->extrude_smooth_path(path.path, false, label, speed);
        }
    }
    return gcode;
}

GCodeGenerator::GCodeOutputStream::~GCodeOutputStream()
{
    delete m_gcode_object;
    this->close();
}

bool GCodeGenerator::GCodeOutputStream::is_error() const
{
    return this->f ? ::ferror(this->f) : false;
}

void GCodeGenerator::GCodeOutputStream::flush()
{
    if (this->f)
        ::fflush(this->f);
}

void GCodeGenerator::GCodeOutputStream::close()
{
    if (this->f)
    {
        ::fclose(this->f);
        this->f = nullptr;
    }
}

void GCodeGenerator::GCodeOutputStream::enable_gcode_object()
{
    if (m_gcode_object)
    {
        delete m_gcode_object;
        m_gcode_object = nullptr;
    }
    m_gcode_object = new GCodeObject();
}

void GCodeGenerator::GCodeOutputStream::write(const char *what)
{
    if (what != nullptr)
    {
        try
        {
            std::string gcode(m_find_replace ? m_find_replace->process_layer(what) : what);

            if (this->f)
            {
                fwrite(gcode.data(), 1, gcode.size(), this->f);
            }

            if (m_gcode_object)
                m_gcode_object->append_text(gcode.c_str());

            if constexpr (PERF_TIMING)
            {
                auto pb0 = std::chrono::steady_clock::now();
                m_processor.process_buffer(gcode);
                m_process_buffer_us.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
                                                  std::chrono::steady_clock::now() - pb0)
                                                  .count(),
                                              std::memory_order_relaxed);
            }
            else
            {
                m_processor.process_buffer(gcode);
            }
        }
        catch (const std::exception &)
        {
            throw;
        }
    }
}

void GCodeGenerator::GCodeOutputStream::writeln(const std::string &what)
{
    if (!what.empty())
        this->write(what.back() == '\n' ? what : what + '\n');
}

void GCodeGenerator::GCodeOutputStream::write_format(const char *format, ...)
{
    va_list args;
    va_start(args, format);

    int buflen;
    {
        va_list args2;
        va_copy(args2, args);
        buflen =
#ifdef _MSC_VER
            ::_vscprintf(format, args2)
#else
            ::vsnprintf(nullptr, 0, format, args2)
#endif
            + 1;
        va_end(args2);
    }

    char buffer[1024];
    bool buffer_dynamic = buflen > 1024;
    char *bufptr = buffer_dynamic ? (char *) malloc(buflen) : buffer;
    int res = ::vsnprintf(bufptr, buflen, format, args);
    if (res > 0)
        this->write(bufptr);

    if (buffer_dynamic)
        free(bufptr);

    va_end(args);
}

double first_travel_start_z(const double writer_z, const std::optional<double> assumed_start_z, const double print_z)
{
    if (writer_z <= std::numeric_limits<double>::epsilon())
        return print_z;
    if (assumed_start_z && *assumed_start_z == writer_z)
        return print_z;
    return writer_z;
}

// Firmware retraction retracts by the firmware's own length whatever the Retraction length, so the extruder retracts,
// and a travel that retracts lifts, with firmware retraction on or a Retraction length above 0. retract_length is the
// layer's: a calibration test's band where one is set.
static bool extruder_retracts(const FullPrintConfig &config, const double retract_length)
{
    return config.use_firmware_retraction.value || retract_length > 0;
}

std::string GCodeGenerator::travel_to_first_position(const Vec3crd &point, const double from_z,
                                                     const ExtrusionRole role,
                                                     const std::function<std::string()> &insert_gcode)
{
    std::string gcode;

    const Vec3d gcode_point = to_3d(this->point_to_gcode(point.head<2>()), unscaled(point.z()));

    if (!EXTRUDER_CONFIG(travel_ramping_lift) && this->last_position)
    {
        if (m_spiral_layer && (this->point_to_gcode(*this->last_position) - gcode_point.head<2>()).norm() <=
                                  spiral_blend_radius(m_config))
        {
            // The spiral filter drops this travel and blends it into the previous layer, so a retract and lift
            // here would stay behind in place at the seam; the layer starts with a plain XY move. A start
            // beyond the blend radius is a real travel the filter keeps and takes the ordinary path.
            gcode += insert_gcode();
            gcode += this->writer().travel_to_xy(gcode_point.head<2>(), "travel to first layer point");
            this->m_avoid_crossing_perimeters.reset_once_modifiers();
            this->last_position = point.head<2>();
        }
        else
        {
            const Vec3crd from{to_3d(*this->last_position, scaled(from_z))};
            gcode = this->travel_to(from, point, role, "travel to first layer point", insert_gcode,
                                    EnforceFirstZ::True);
        }
    }
    else
    {
        // The position is unknown after start or tool-change G-code. With first_travel_combine_z the
        // Z-first lift, the XY travel and the Z drop become one XYZ move, and the firmware interpolates
        // from wherever the custom G-code left the nozzle.
        const bool combine_z = m_config.first_travel_combine_z.value && !this->last_position;

        double lift{EXTRUDER_CONFIG(travel_ramping_lift) ? EXTRUDER_CONFIG(travel_max_lift)
                                                         : EXTRUDER_CONFIG(retract_lift)};
        const double upper_limit = EXTRUDER_CONFIG(retract_lift_below);
        const double lower_limit = EXTRUDER_CONFIG(retract_lift_above);
        if ((lower_limit > 0 && gcode_point.z() < lower_limit) || (upper_limit > 0 && gcode_point.z() > upper_limit))
        {
            lift = 0.0;
        }

        if (extruder_retracts(m_config,
                              this->banded(CalibrationStateId::RetractionLength, EXTRUDER_CONFIG(retract_length))) &&
            !this->last_position)
        {
            if (!this->last_position || EXTRUDER_CONFIG(retract_before_travel) <
                                            (this->point_to_gcode(*this->last_position) - gcode_point.head<2>()).norm())
            {
                gcode += this->writer().retract();
                if (!combine_z)
                    gcode += this->writer().travel_to_z_force(from_z + lift, "lift");
            }
        }

        const std::string comment{"move to first layer point"};

        gcode += insert_gcode();
        if (combine_z)
        {
            DBG_COUNT("FIRST_TRAVEL_COMBINED_Z");
            gcode += this->writer().travel_to_xyz_force(gcode_point, comment);
        }
        else
        {
            gcode += this->writer().travel_to_xy_force(gcode_point.head<2>(), comment);
            gcode += this->writer().travel_to_z_force(gcode_point.z(), comment);
        }

        this->m_avoid_crossing_perimeters.reset_once_modifiers();
        this->last_position = point.head<2>();
        this->writer().update_position(gcode_point);
    }

    this->m_moved_to_first_layer_point = true;
    return gcode;
}

double cap_speed(double speed, const FullPrintConfig &config, int extruder_id, const ExtrusionAttributes &path_attr,
                 bool auto_calculated = false)
{
    // Volumetric flow cap: filament Max volumetric flow, clamped by the hidden print-level
    // Max volumetric speed when it is set lower, over the region's Flow ratio. Max print speed
    // ceiling for auto-calculated speeds (checkbox or individual speed=0).
    speed = volumetric_speed_cap(speed, region_max_volumetric_flow(config, extruder_id), path_attr.mm3_per_mm,
                                 effective_max_print_speed(config, extruder_id), auto_calculated);
    if (path_attr.role == ExtrusionRole::InternalInfill)
    {
        const double infill_cap{path_attr.maybe_self_crossing
                                    ? config.filament_infill_max_crossing_speed.get_at(extruder_id)
                                    : config.filament_infill_max_speed.get_at(extruder_id)};
        if (infill_cap > 0)
        {
            speed = std::min(speed, infill_cap);
        }
    }

    return speed;
}

std::string GCodeGenerator::_extrude(const ExtrusionAttributes &path_attr, const Geometry::ArcWelder::Path &path,
                                     const std::string_view description, double speed,
                                     const EmitModifiers &emit_modifiers)
{
    std::string gcode;
    const std::string_view description_bridge = path_attr.role.is_bridge() ? " (bridge)"sv : ""sv;

    const bool has_active_instance{m_label_objects.has_active_instance()};
    if (m_writer.multiple_extruders && has_active_instance)
    {
        gcode += m_label_objects.maybe_change_instance(m_writer);
    }

    // The travel from the last known position to the path's first point, at the path's height
    const auto travel_to_path = [&]()
    {
        std::string comment = "move to first ";
        comment += description;
        comment += description_bridge;
        comment += " point";
        const Vec3crd from{to_3d(*this->last_position, scaled(this->m_last_layer_z))};
        const Vec3crd to{to_3d(path.front().point,
                               scaled(this->m_last_layer_z + (path.front().height_fraction - 1.0) * path_attr.height))};
        return this->travel_to(
            from, to, path_attr.role, comment,
            [this]() { return m_writer.multiple_extruders ? "" : m_label_objects.maybe_change_instance(m_writer); });
    };

    if (!this->last_position)
    {
        const double z = this->m_last_layer_z;
        const std::string comment{"move to print after unknown position"};
        gcode += this->retract_and_wipe();
        gcode += m_writer.multiple_extruders ? "" : m_label_objects.maybe_change_instance(m_writer);
        gcode += this->m_writer.travel_to_xy(this->point_to_gcode(path.front().point), comment);
        gcode += this->m_writer.travel_to_z_force(z, comment);
    }
    else if (this->last_position != path.front().point)
    {
        gcode += travel_to_path();
    }

    // A calibration test's command for the path's cell, after the travel to a drawn path and before the unretraction
    if (m_calibration_schedule && path_attr.drawn_cell)
        gcode += m_calibration_schedule->at_path(*path_attr.drawn_cell, this->on_first_layer(), m_writer);

    // compensate retraction
    gcode += this->unretract();

    if (m_writer.multiple_extruders && !has_active_instance)
    {
        gcode += m_label_objects.maybe_change_instance(m_writer);
    }

    if (!m_held_color_changes.empty())
    {
        // A waiting colour change runs its script here, where its text is written, with the extruder loaded here. It
        // is for every object, but a printer may skip the lines of a cancelled object's label. The open label stops
        // before it and starts again after it.
        const bool labelled = m_print->config().gcode_label_objects.value != LabelObjectsStyle::Disabled;
        if (labelled)
            gcode += m_label_objects.maybe_stop_instance();
        const Vec3d position_before = m_writer.get_position();
        for (const HeldColorChange &held : m_held_color_changes)
        {
            // Counts a colour change written on a later layer than its own
            if (held.layer_index != m_layer_index)
                DBG_COUNT("COLOR_CHANGE_HELD_LATE");
            gcode += ProcessLayer::emit_custom_gcode_per_print_z(*this, *held.item, m_writer.extruder()->id(),
                                                                 m_print->config());
        }
        m_held_color_changes.clear();
        if (labelled)
            gcode += m_label_objects.maybe_change_instance(m_writer);
        // A script that reports another position is followed by a travel back to the path, and a script that reports
        // a retraction by the move back of the filament. A script that reports neither gets no line here.
        if (m_writer.get_position() != position_before)
        {
            // A reported position always sets the last position
            assert(this->last_position);
            gcode += travel_to_path();
        }
        if (m_writer.extruder()->retracted() > 0. || m_writer.extruder()->restart_extra() > 0.)
            gcode += this->unretract();
    }

    // adjust acceleration
    if (m_config.default_acceleration.value > 0)
    {
        double acceleration;
        if (this->on_first_layer() && m_config.first_layer_acceleration.value > 0)
        {
            acceleration = m_config.first_layer_acceleration.value;
        }
        else if (this->object_layer_over_raft() && m_config.first_layer_acceleration_over_raft.value > 0)
        {
            acceleration = m_config.first_layer_acceleration_over_raft.value;
        }
        else if (path_attr.role.is_bridge() && path_attr.role.is_perimeter())
        {
            // A wall over air takes its own overhang acceleration, else its wall's, else the default.
            const double overhang_acceleration = overhang_role_acceleration(m_config, path_attr.role);
            acceleration = overhang_acceleration > 0 ? overhang_acceleration : m_config.default_acceleration.value;
        }
        else if (m_config.bridge_acceleration.value > 0 && path_attr.role == ExtrusionRole::BridgeInfill)
        {
            acceleration = m_config.bridge_acceleration.value;
        }
        else if (m_config.top_solid_infill_acceleration > 0 && path_attr.role == ExtrusionRole::TopSolidInfill)
        {
            acceleration = m_config.top_solid_infill_acceleration.value;
        }
        else if (m_config.solid_infill_acceleration > 0 && path_attr.role.is_solid_infill())
        {
            acceleration = m_config.solid_infill_acceleration.value;
        }
        else if (m_config.infill_acceleration.value > 0 && path_attr.role.is_infill())
        {
            acceleration = m_config.infill_acceleration.value;
        }
        else if (m_config.external_perimeter_acceleration > 0 && path_attr.role.is_external_perimeter())
        {
            acceleration = m_config.external_perimeter_acceleration.value;
        }
        else if (m_config.perimeter_acceleration.value > 0 && path_attr.role.is_perimeter())
        {
            acceleration = m_config.perimeter_acceleration.value;
        }
        else
        {
            acceleration = m_config.default_acceleration.value;
        }
        gcode += m_writer.set_print_acceleration((unsigned int) floor(acceleration + 0.5));
    }

    // calculate extrusion length per distance unit; Flow ratio multiplies the filament's Extrusion multiplier.
    // A ratio out of bounds prints at the nearer bound. None is expected: the load holds a file's value to the
    // setting's range and the console refuses a typed one.
    if (!flow_ratio_in_bounds(m_config.print_flow_ratio.value))
        DBG_COUNT("FLOW_RATIO_OUT_OF_BOUNDS");
    double e_per_mm = m_writer.extruder()->e_per_mm3() * path_attr.mm3_per_mm *
                      flow_ratio_factor(m_config.print_flow_ratio.value);
    if (m_writer.extrusion_axis().empty())
        // gcfNoExtrusion
        e_per_mm = 0;

    // When top_surface_flow_reduction is set, reduce flow for all TopSolidInfill extrusions.
    // The percentage is subtracted from 100% (e.g., 3% reduction = 97% flow).
    if (path_attr.role == ExtrusionRole::TopSolidInfill && m_config.top_surface_flow_reduction.value > 0)
    {
        double flow_multiplier = 1.0 - (m_config.top_surface_flow_reduction.value / 100.0);
        e_per_mm *= flow_multiplier;
    }

    // For interlocking perimeters, adjust flow dynamically based on what's directly below
    // using the Layer Context API. This ensures proper bonding when printing on interlocking,
    // and prevents blobs when printing on solid infill or first layers.

    // Map from path segment index to flow multiplier (for segment splitting)
    std::vector<double> segment_flow_multipliers;
    std::vector<double> segment_width_scales;
    std::vector<double> segment_height_scales;

    // When a segment crosses from interlocking to non-interlocking (or vice versa), we need to
    // split it at the boundary. A single segment may cross multiple boundaries.
    // For each segment index, store a list of (fraction, over_interlocking) pairs indicating
    // where transitions occur and what the new state is after each transition.
    struct BoundaryCrossing
    {
        double fraction;        // 0-1, where along segment the crossing occurs
        bool over_interlocking; // state AFTER this crossing point
    };
    std::vector<std::vector<BoundaryCrossing>> segment_boundary_crossings;

    // Per-segment bridge zone detection, for slowing solid infill over bridges
    std::vector<bool> segment_over_bridge; // Per-segment: true if any sampled point is over bridge zone
    double over_bridge_speed_value = 0;    // Pre-computed over_bridge_speed (mm/s), 0 if disabled

    float base_width = path_attr.width;
    float base_height = path_attr.height;

    float current_width = base_width;
    float current_height = base_height;

    double base_over_extrusion_multiplier = 1.0; // Default to 100% if not interlocking

    if (path_attr.role == ExtrusionRole::InterlockingPerimeter && m_layer != nullptr && !path.empty())
    {
        // Interlocking perimeters use different flow rates based on:
        // 1. Perimeter index (outermost = 0, innermost = highest)
        // 2. Layer parity (odd vs even layers have different interlocking patterns)
        // 3. What's below (reduce to 100% when over infill)

        // Base interlocking flow rates. Overlap bonding is handled geometrically
        // in Fill.cpp via spacing reduction (like perimeter/perimeter overlap).
        // Boundary flow (3 + 2*sqrt(2)) / 4 ~ 1.457: derived so outer edge aligns
        // with 100% bead and gap to first 200% matches the 200%<->200% gap.
        const double base_flow = 1.0;
        const double outer_flow_rate = (3.0 + 2.0 * 1.41421356) / 4.0; // ~1.457
        const double main_flow_rate = 2.0;

        // Determine if this is an odd layer
        const bool is_odd_layer = (m_layer->id() % 2) == 1;

        // Get perimeter index (0 = outermost, higher = more inner)
        const uint16_t shell_index = path_attr.perimeter_index.value_or(0);

        const int total_interlock_count = m_config.interlock_perimeter_count.value;
        const uint16_t innermost_index = (total_interlock_count > 0) ? (total_interlock_count - 1) : 0;

        // Calculate the base flow rate for this perimeter based on position and layer parity
        base_over_extrusion_multiplier = main_flow_rate; // Default to main flow

        if (shell_index == 0)
        {
            // Outermost shell
            if (is_odd_layer)
            {
                // Odd layers: outermost touches real perimeters with overlap
                base_over_extrusion_multiplier = base_flow; // 100% - no over-extrusion
            }
            else
            {
                // Even layers: outermost has gaps on both sides
                base_over_extrusion_multiplier = outer_flow_rate; // 50% of added strength
            }
        }
        // shell_index == 1 on odd layers: falls through to main_flow_rate (200%)
        // Mirror the outer pattern on the inner edge for better interlocking
        else if (shell_index == innermost_index && is_odd_layer)
        {
            // Odd layers: innermost bead uses outer_flow_rate (mirrors index 1 on outside)
            base_over_extrusion_multiplier = outer_flow_rate; // 50% of added strength
        }
        else if (shell_index == innermost_index && !is_odd_layer)
        {
            // Even layers: innermost bead uses base_flow (mirrors index 0 on odd layers)
            base_over_extrusion_multiplier = base_flow; // 100% - no over-extrusion
        }
        // shell_index == (innermost_index - 1) on even layers: falls through to main_flow_rate (200%)
        // All other shells use main_flow_rate (full over-extrusion)

        const double scale_factor = sqrt(base_over_extrusion_multiplier);

        // Extract points from ArcWelder::Path
        Polyline segment;
        if (this->last_position)
        {
            segment.points.push_back(*this->last_position);
        }
        for (const auto &arc_segment : path)
        {
            segment.points.push_back(arc_segment.point);
        }

        if (!segment.points.empty() && segment.points.size() >= 2)
        {
            // Each segment of the perimeter loop can be over different features below
            // (interlocking perimeters, solid infill, sparse infill, etc.)
            // Query each segment and build flow multiplier map

            segment_flow_multipliers.resize(path.size(), base_over_extrusion_multiplier); // DEFAULT to over-extrude
            segment_width_scales.resize(path.size(), scale_factor);
            segment_height_scales.resize(path.size(), scale_factor);

            // Flow logic:
            //   - Over interlocking below, or over a void with no feature: full over-extrusion flow
            //   - Over other features (solid, bridge, sparse, perimeters): 100% flow
            // Full flow over voids is needed because interlocking channels may not have
            // material below but still need bonding with the layer above.
            const Layer::RoleIndex *index_below = nullptr;
            const Layer::RoleIndex *index_above = nullptr;
            if (m_layer && m_layer->lower_layer)
                index_below = &m_layer->get_role_index_for_layer(m_layer->lower_layer);
            if (m_layer && m_layer->upper_layer)
                index_above = &m_layer->get_role_index_for_layer(m_layer->upper_layer);

            if (index_below)
            {
                // Default to 100% flow (conservative), only over-extrude when over interlocking
                for (size_t i = 0; i < path.size(); ++i)
                {
                    segment_flow_multipliers[i] = 1.0;
                    segment_width_scales[i] = 1.0;
                    segment_height_scales[i] = 1.0;
                }

                // Initialize boundary crossing vectors - one list per segment
                segment_boundary_crossings.resize(path.size());

                // Elevated flow requires interlocking zone both below AND above.
                // Boundary detection uses a composite check so segments split at
                // either zone boundary, not just the below zone.
                const bool has_zone_below = index_below->has_interlocking_zone();
                const bool has_zone_above = index_above && index_above->has_interlocking_zone();

                // Composite check: elevated when in interlocking zone below AND above
                auto is_elevated = [&](const Point &pt) -> bool
                {
                    if (!has_zone_below || !index_below->in_interlocking_zone(pt))
                        return false;
                    if (!has_zone_above || !index_above->in_interlocking_zone(pt))
                        return false;
                    return true;
                };

                Point current_point = segment.points.empty() ? Point(0, 0) : segment.points[0];
                bool current_over_interlocking = is_elevated(current_point);

                for (size_t i = 0; i < path.size(); ++i)
                {
                    Point end_point = path[i].point;

                    bool end_elevated = is_elevated(end_point);

                    if (end_elevated)
                    {
                        segment_flow_multipliers[i] = base_over_extrusion_multiplier;
                        segment_width_scales[i] = scale_factor;
                        segment_height_scales[i] = scale_factor;
                    }

                    bool end_over_interlocking = end_elevated;

                    // Boundary detection: split segments at transitions in the composite
                    // elevated state (either zone boundary, below or above).
                    if (has_zone_below && has_zone_above)
                    {
                        // Sampling interval based on interlock_flow_detection setting
                        double sample_interval_mm = 1.0; // Default: Precise
                        switch (m_config.interlock_flow_detection.value)
                        {
                        case ifdPrecise:
                            sample_interval_mm = 1.0;
                            break;
                        case ifdStandard:
                            sample_interval_mm = 2.0;
                            break;
                        case ifdRelaxed:
                            sample_interval_mm = 4.0;
                            break;
                        case ifdMinimal:
                            sample_interval_mm = 8.0;
                            break;
                        }

                        // Binary search between two points with different elevated states
                        auto find_interlocking_boundary = [&is_elevated](const Point &p1, const Point &p2) -> Point
                        {
                            Point elevated_pt = p1;
                            Point normal_pt = p2;
                            if (!is_elevated(p1))
                                std::swap(elevated_pt, normal_pt);

                            const coord_t min_precision = scaled<coord_t>(0.1);
                            coord_t distance = coord_t((normal_pt - elevated_pt).cast<double>().norm());

                            while (distance > min_precision)
                            {
                                Point mid((elevated_pt.x() + normal_pt.x()) / 2, (elevated_pt.y() + normal_pt.y()) / 2);
                                if (is_elevated(mid))
                                    elevated_pt = mid;
                                else
                                    normal_pt = mid;
                                distance = coord_t((normal_pt - elevated_pt).cast<double>().norm());
                            }

                            return Point((elevated_pt.x() + normal_pt.x()) / 2, (elevated_pt.y() + normal_pt.y()) / 2);
                        };

                        // Calculate segment direction for fraction computation
                        Vec2d seg_dir(double(end_point.x() - current_point.x()),
                                      double(end_point.y() - current_point.y()));
                        double seg_length_sq = seg_dir.squaredNorm();
                        double seg_len = std::sqrt(seg_length_sq);

                        // Helper to compute fraction along segment for a point
                        auto point_to_fraction = [&current_point, &seg_dir, seg_length_sq](const Point &pt) -> double
                        {
                            if (seg_length_sq < 1.0)
                                return 0.0;
                            Vec2d to_pt(double(pt.x() - current_point.x()), double(pt.y() - current_point.y()));
                            double frac = to_pt.dot(seg_dir) / seg_length_sq;
                            return std::clamp(frac, 0.0, 1.0);
                        };

                        // Collect crossings with binary search refinement
                        std::vector<std::pair<double, bool>> crossings; // (fraction, entering_elevated)

                        Point last_known_state_pt = current_point;
                        bool last_known_state = current_over_interlocking;

                        // Check if endpoints differ - if so, there's definitely a crossing
                        if (current_over_interlocking != end_over_interlocking)
                        {
                            Point boundary = find_interlocking_boundary(current_point, end_point);
                            double frac = point_to_fraction(boundary);
                            crossings.emplace_back(frac, end_over_interlocking);
                            last_known_state_pt = boundary;
                            last_known_state = end_over_interlocking;
                        }

                        // For long segments, sample to detect exit-and-reenter patterns
                        double seg_len_mm = unscale<double>(seg_len);
                        if (seg_len_mm > sample_interval_mm)
                        {
                            int num_samples = std::max(1, (int) (seg_len_mm / sample_interval_mm));

                            // Reset tracking for sampling pass
                            last_known_state_pt = current_point;
                            last_known_state = current_over_interlocking;
                            crossings.clear(); // Rebuild with precise boundaries

                            for (int s = 1; s <= num_samples; ++s)
                            {
                                double frac = double(s) / double(num_samples + 1);
                                Point sample_pt(current_point.x() + coord_t(frac * (end_point.x() - current_point.x())),
                                                current_point.y() +
                                                    coord_t(frac * (end_point.y() - current_point.y())));
                                bool sample_elevated = is_elevated(sample_pt);

                                if (sample_elevated != last_known_state)
                                {
                                    Point boundary = find_interlocking_boundary(last_known_state_pt, sample_pt);
                                    double boundary_frac = point_to_fraction(boundary);
                                    crossings.emplace_back(boundary_frac, sample_elevated);
                                }

                                last_known_state_pt = sample_pt;
                                last_known_state = sample_elevated;
                            }

                            // Check final segment from last sample to endpoint
                            if (end_over_interlocking != last_known_state)
                            {
                                Point boundary = find_interlocking_boundary(last_known_state_pt, end_point);
                                double boundary_frac = point_to_fraction(boundary);
                                crossings.emplace_back(boundary_frac, end_over_interlocking);
                            }
                        }

                        // Sort crossings by fraction and convert to BoundaryCrossing format
                        if (!crossings.empty())
                        {
                            std::sort(crossings.begin(), crossings.end(),
                                      [](const auto &a, const auto &b) { return a.first < b.first; });

                            for (const auto &[frac, entering] : crossings)
                            {
                                BoundaryCrossing crossing;
                                crossing.fraction = frac;
                                crossing.over_interlocking = entering;
                                segment_boundary_crossings[i].push_back(crossing);
                            }
                        }
                    }

                    current_point = end_point;
                    current_over_interlocking = end_over_interlocking;
                }
            }

            // Set initial width/height for first segment
            if (segment_width_scales.size() > 1 && segment_height_scales.size() > 1)
            {
                current_width = base_width * segment_width_scales[1];
                current_height = base_height * segment_height_scales[1];
            }
        }
    }

    // A bead wider than its feature's nominal width: with a max volumetric flow configured, that
    // declared ceiling governs (cap_speed applies it against the actual flow); with none, the
    // bead is slowed proportionally so its rate stays at what the feature speed implies at
    // nominal width - the only safe reference without a declared extruder limit. Of the bridge
    // roles only Bridge infill is held: it carries a ratio only on a strand the bridge fit widened
    // with its flow. The others are re-checked here because a path can gain the Bridge modifier
    // after the ratio is set.
    const bool flow_held = path_attr.flow_ratio > 1.f &&
                           (!path_attr.role.is_bridge() || path_attr.role == ExtrusionRole::BridgeInfill) &&
                           region_max_volumetric_flow(m_config, m_writer.extruder()->id()) <= 0.;

    // Bridge zone detection for over-bridge speed adjustment
    // For SolidInfill and TopSolidInfill, detect segments above bridge zones on the layer below
    // and apply over_bridge_speed to segments that pass over bridge areas.
    // Short segments (< 8mm): check start, midpoint, end.
    // Long segments (>= 8mm): sample every 4mm along the segment.
    // Breaks on first bridge hit per segment, so the remaining sample points are not checked.
    if ((path_attr.role == ExtrusionRole::SolidInfill || path_attr.role == ExtrusionRole::TopSolidInfill) &&
        m_layer != nullptr && m_layer->lower_layer != nullptr && !path.empty())
    {
        const double solid_infill_speed = m_config.get_abs_value("solid_infill_speed");
        const double obs = m_config.get_abs_value("over_bridge_speed", solid_infill_speed);
        if (obs > 0)
        {
            const Layer::RoleIndex &index_below = m_layer->get_role_index_for_layer(m_layer->lower_layer);
            if (index_below.has_bridge_zone())
            {
                // Same flow policy as the main speed, so a path does not jump to an unheld rate
                // on entering the zone.
                const double obs_held = flow_held ? obs / double(path_attr.flow_ratio) : obs;
                over_bridge_speed_value = cap_speed(obs_held, m_config, m_writer.extruder()->id(), path_attr);
                segment_over_bridge.resize(path.size(), false);

                Point current_point = this->last_position ? *this->last_position : path.front().point;

                for (size_t i = 0; i < path.size(); ++i)
                {
                    const Point &end_point = path[i].point;
                    const Vec2d dir = (end_point - current_point).cast<double>();
                    const double seg_len = dir.norm();

                    if (seg_len < scale_(8.0))
                    {
                        // Short segment (< 8mm): check start, midpoint, end
                        const Point mid((current_point.x() + end_point.x()) / 2,
                                        (current_point.y() + end_point.y()) / 2);
                        segment_over_bridge[i] = index_below.in_bridge_zone(current_point) ||
                                                 index_below.in_bridge_zone(mid) ||
                                                 index_below.in_bridge_zone(end_point);
                    }
                    else
                    {
                        // Long segment (>= 8mm): sample every 4mm, break on first hit
                        const int num_steps = (int) std::ceil(seg_len / scale_(4.0));
                        const Vec2d start_d = current_point.cast<double>();
                        for (int s = 0; s <= num_steps; ++s)
                        {
                            const double t = (double) s / num_steps;
                            const Point pt((coord_t) (start_d.x() + t * dir.x()),
                                           (coord_t) (start_d.y() + t * dir.y()));
                            if (index_below.in_bridge_zone(pt))
                            {
                                segment_over_bridge[i] = true;
                                break;
                            }
                        }
                    }

                    current_point = end_point;
                }
            }
        }
    }

    // set speed
    const bool speed_was_default = (speed == -1);
    // The speed the caller gave the whole path, for the overhang speed curve's anchor.
    const double requested_speed = speed;
    // A wall over air whose overhang speed is a percentage of its automatic speed: the speed is above 0 and
    // not derived again, but it is capped as an automatic speed
    OverhangRoleSpeed flat_overhang = {};
    if (speed == -1)
    {
        if (path_attr.role == ExtrusionRole::Perimeter)
        {
            speed = m_config.get_abs_value("perimeter_speed");
        }
        else if (path_attr.role == ExtrusionRole::ExternalPerimeter)
        {
            speed = m_config.get_abs_value("external_perimeter_speed");
        }
        else if (path_attr.role.is_serpentine() && !path_attr.role.is_bridge())
        {
            // Serpentine reuses external-perimeter speed; overhanging serpentine
            // carries Bridge and falls through to the overhang branch below.
            speed = m_config.get_abs_value("external_perimeter_speed");
        }
        else if (path_attr.role.is_bridge())
        {
            assert(path_attr.role.is_perimeter() || path_attr.role == ExtrusionRole::BridgeInfill);
            // A wall over air takes its own overhang speed; bridge infill keeps the bridge speed. A
            // percentage of an automatic wall speed is of the automatic speed of this path's own bead.
            const int role_ext_id = m_writer.extruder()->id();
            const double role_max_volumetric_flow = region_max_volumetric_flow(m_config, role_ext_id);
            flat_overhang = bridge_flagged_role_speed(
                m_config, path_attr.role,
                ExtrusionProcessor::overhang_band_reference(m_config, path_attr.role, role_max_volumetric_flow,
                                                            effective_max_print_speed(m_config, role_ext_id),
                                                            path_attr.mm3_per_mm),
                role_max_volumetric_flow);
            speed = flat_overhang.speed;
        }
        else if (path_attr.role == ExtrusionRole::InternalInfill)
        {
            speed = m_config.get_abs_value("infill_speed");
        }
        else if (path_attr.role == ExtrusionRole::SolidInfill)
        {
            speed = m_config.get_abs_value("solid_infill_speed");
        }
        else if (path_attr.role == ExtrusionRole::InfillOverBridge)
        {
            const double solid_infill_speed = m_config.get_abs_value("solid_infill_speed");
            const double over_bridge_speed{m_config.get_abs_value("over_bridge_speed", solid_infill_speed)};
            speed = (over_bridge_speed > 0) ? over_bridge_speed : solid_infill_speed;
        }
        else if (path_attr.role == ExtrusionRole::TopSolidInfill)
        {
            speed = m_config.get_abs_value("top_solid_infill_speed");
        }
        else if (path_attr.role == ExtrusionRole::Ironing)
        {
            speed = m_config.get_abs_value("ironing_speed");
        }
        else if (path_attr.role == ExtrusionRole::InterlockingPerimeter)
        {
            speed = m_config.get_abs_value("perimeter_speed");
        }
        else
        {
            // Fallback for any unhandled role: print slow at 1/4 of perimeter speed.
            speed = m_config.get_abs_value("perimeter_speed") * 0.25;
        }
    }
    // Auto speed: calculate from filament MVF when auto_speed manages this role, or when speed=0.
    // Small perimeters pass pre-computed speed (speed_was_default=false) - respect that.
    // Ironing is fully independent - never auto-calculated.
    bool auto_calculated = false;
    if (m_config.auto_speed.value && (speed_was_default || !path_attr.role.is_perimeter()) &&
        !path_attr.role.is_bridge() && path_attr.role != ExtrusionRole::Ironing &&
        path_attr.role != ExtrusionRole::InfillOverBridge)
        auto_calculated = true;
    else if (speed == 0 && path_attr.role != ExtrusionRole::Ironing)
        auto_calculated = true;

    if (auto_calculated)
    {
        int ext_id = m_writer.extruder()->id();
        double vol = region_max_volumetric_flow(m_config, ext_id);
        double max_speed = effective_max_print_speed(m_config, ext_id);
        if (vol > 0)
        {
            // InterlockingPerimeter: the base bead's width times height, the area the per-piece feed
            // is held to, so a piece at multiplier m runs at the limit over m times that area.
            double mm3 = (path_attr.role == ExtrusionRole::InterlockingPerimeter)
                             ? double(path_attr.width) * double(path_attr.height)
                             : path_attr.mm3_per_mm;
            speed = std::min(vol / mm3, max_speed);
        }
        assert(speed > 0 && "auto_calculated but MVF not set - validator should have caught this");
    }
    if (this->on_first_layer())
    {
        // First layer speeds are ceilings: a feature already configured slower keeps its own speed.
        // Solid infill (bottom and top) answers to first_layer_infill_speed when that is set,
        // otherwise to first_layer_speed like every other feature. Zero disables the ceiling.
        const double first_layer_infill_speed{m_config.get_abs_value("first_layer_infill_speed", speed)};
        const double first_layer_speed{m_config.get_abs_value("first_layer_speed", speed)};
        const bool solid = path_attr.role == ExtrusionRole::SolidInfill ||
                           path_attr.role == ExtrusionRole::TopSolidInfill;
        if (solid && first_layer_infill_speed > 0)
            speed = std::min(speed, first_layer_infill_speed);
        else if (first_layer_speed > 0)
            speed = std::min(speed, first_layer_speed);
    }
    else if (this->object_layer_over_raft())
    {
        const double over_raft_speed{m_config.get_abs_value("first_layer_speed_over_raft", speed)};
        if (over_raft_speed > 0)
            speed = std::min(speed, over_raft_speed);
    }

    ExtrusionProcessor::OverhangSpeeds dynamic_print_and_fan_speeds = {-1.f, -1.f};
    if (path_attr.overhang_attributes.has_value())
    {
        // A percentage band is of the wall kind's speed: External perimeters for an external path,
        // Perimeters for an inner one, each derived from the path's flow when left to auto
        const int reference_ext_id = m_writer.extruder()->id();
        const ExtrusionProcessor::OverhangBandReference band_reference = ExtrusionProcessor::overhang_band_reference(
            m_config, path_attr.role, region_max_volumetric_flow(m_config, reference_ext_id),
            effective_max_print_speed(m_config, reference_ext_id), path_attr.mm3_per_mm);
        const double overhang_reference_speed = cap_speed(band_reference.speed, m_config, reference_ext_id, path_attr,
                                                          band_reference.automatic);

        // A wall printed over air starts its overhang speed curve at the speed of the wall it belongs
        // to, so the overhang speed fields do not set it; every other path starts at its own speed.
        double curve_anchor = speed;
        const bool overhang_role_curve = m_config.enable_dynamic_overhang_speeds.value && path_attr.role.is_bridge() &&
                                         path_attr.role.is_perimeter();
        if (overhang_role_curve)
        {
            const int ext_id = m_writer.extruder()->id();
            const bool first_layer = this->on_first_layer();
            const float layer_height = (m_layer != nullptr) ? float(m_layer->height) : path_attr.height;
            OverhangCurveAnchorInput anchor_input;
            anchor_input.precomputed_speed = speed_was_default ? -1. : requested_speed;
            anchor_input.max_volumetric_flow = region_max_volumetric_flow(m_config, ext_id);
            anchor_input.max_print_speed = effective_max_print_speed(m_config, ext_id);
            anchor_input.wall_mm3_per_mm = overhang_wall_mm3_per_mm(m_config, path_attr.role.is_external(),
                                                                    float(m_config.nozzle_diameter.get_at(ext_id)),
                                                                    layer_height, first_layer);
            if (anchor_input.wall_mm3_per_mm <= 0)
            {
                // The configured wall width makes no bead at this layer height: use the path's own.
                DBG_COUNT("OVERHANG_CURVE_WALL_BEAD_FALLBACK");
                anchor_input.wall_mm3_per_mm = path_attr.mm3_per_mm;
            }
            anchor_input.first_layer = first_layer;
            anchor_input.over_raft = !first_layer && this->object_layer_over_raft();
            curve_anchor = overhang_curve_anchor(m_config, path_attr.role, anchor_input);
        }

        dynamic_print_and_fan_speeds = ExtrusionProcessor::calculate_overhang_speed(path_attr, this->m_config,
                                                                                    m_writer.extruder()->id(),
                                                                                    float(overhang_reference_speed),
                                                                                    float(curve_anchor),
                                                                                    m_current_dynamic_fan_speed);

        if (overhang_role_curve)
        {
            DBG_COUNT("OVERHANG_CURVE_WALL_ANCHOR");
            const OverhangAttributes &overhang = *path_attr.overhang_attributes;
            const char *kind = path_attr.role.is_serpentine() ? "serpentine"
                               : path_attr.role.is_external() ? "external"
                                                              : "inner";
            dbg_log(DBG_PERIMETERS, (m_layer != nullptr) ? m_layer->print_z : 0., "OVHCURVE",
                    "kind=%s old_anchor=%.3f new_anchor=%.3f small=%d start=%.4f end=%.4f prox=%.4f w=%.4f ref=%.3f "
                    "result=%.3f",
                    kind, speed, curve_anchor, speed_was_default ? 0 : 1, overhang.start_distance_from_prev_layer,
                    overhang.end_distance_from_prev_layer, overhang.proximity_to_curled_lines, path_attr.width,
                    overhang_reference_speed, dynamic_print_and_fan_speeds.print_speed);
        }
    }

    if (dynamic_print_and_fan_speeds.print_speed > -1)
    {
        if (path_attr.role != ExtrusionRole::InterlockingPerimeter)
        {
            // calculate_overhang_speed() returns a configured band speed exactly, or a speed between two bands
            // rounded to a fixed grid. The cap_speed() volumetric limit below, and the per-layer CoolingBuffer
            // rescaling further downstream, can change it again, so the final G-code F values are not all on
            // that grid. Do NOT re-quantize after those stages: rounding a volumetric-capped speed back up
            // would exceed max_volumetric_speed and defeat the flow safety limit.
            speed = dynamic_print_and_fan_speeds.print_speed;
        }
    }
    else
    {
        // The flat overhang speed governs the path: the overhang speed curve did not replace it
        if (flat_overhang.percent_of_auto)
            DBG_COUNT("OVERHANG_SPEED_PERCENT_OF_AUTO");
        if (flat_overhang.no_reference)
            DBG_COUNT("OVERHANG_SPEED_PERCENT_NO_REFERENCE");
    }

    // Cap speed with filament volumetric limit.
    // An interlocking perimeter is not capped here: its pieces carry different flow multipliers,
    // so each piece takes its feed from interlocking_piece_feedrate() in the extrusion loop.
    if (path_attr.role != ExtrusionRole::InterlockingPerimeter)
    {
        if (flow_held)
            speed /= double(path_attr.flow_ratio);
        // A percentage of an automatic speed is automatic too, so it never exceeds the maximum print speed
        speed = cap_speed(speed, m_config, m_writer.extruder()->id(), path_attr,
                          auto_calculated || flat_overhang.percent_of_auto);
    }

    double F = speed * 60; // convert mm/sec to mm/min

    // Pre-scan to check whether any segment will produce actual movement.
    // If the entire path is zero-length (all quantized endpoints identical), skip emitting
    // metadata (WIDTH, HEIGHT) and feedrate to avoid orphaned comments and redundant F lines.
    bool path_has_movement = false;
    {
        Vec2d prev_q = GCodeFormatter::quantize(this->point_to_gcode(path.front().point));
        for (auto check_it = std::next(path.begin()); check_it != path.end(); ++check_it)
        {
            Vec2d p_q = GCodeFormatter::quantize(this->point_to_gcode(check_it->point));
            if (p_q != prev_q)
            {
                path_has_movement = true;
                break;
            }
            prev_q = p_q;
        }
    }
    if (!path_has_movement)
        return gcode;

    // An interlocking path with no per-piece flow data has no volumetric cap of any kind
    if (path_attr.role == ExtrusionRole::InterlockingPerimeter && segment_flow_multipliers.empty())
        DBG_COUNT("IL_PATH_WITHOUT_FLOW_CAP");

    // extrude arc or line
    if (m_enable_extrusion_role_markers)
    {
        if (GCodeExtrusionRole role = extrusion_role_to_gcode_extrusion_role(path_attr.role);
            role != m_last_extrusion_role)
        {
            m_last_extrusion_role = role;
            if (m_enable_extrusion_role_markers)
            {
                char buf[32];
                sprintf(buf, ";_EXTRUSION_ROLE:%d\n", int(m_last_extrusion_role));
                gcode += buf;
            }
        }
    }

    // adds processor tags and updates processor tracking data
    // MultiMaterial::Writer may generate GCodeProcessor::Height_Tag lines without updating m_last_height
    // so, if the last role was GCodeExtrusionRole::WipeTower we force export of GCodeProcessor::Height_Tag lines
    bool last_was_wipe_tower = (m_last_processor_extrusion_role == GCodeExtrusionRole::WipeTower);
    assert(is_decimal_separator_point());

    if (GCodeExtrusionRole role = extrusion_role_to_gcode_extrusion_role(path_attr.role);
        role != m_last_processor_extrusion_role)
    {
        m_last_processor_extrusion_role = role;
        char buf[64];
        sprintf(buf, ";%s%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role).c_str(),
                gcode_extrusion_role_to_string(m_last_processor_extrusion_role).c_str());
        gcode += buf;
    }

    if (last_was_wipe_tower || m_last_width != current_width)
    {
        m_last_width = current_width;
        gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Width) +
                 format_width(m_last_width) + "\n";
    }

    if (last_was_wipe_tower || std::abs(m_last_height - current_height) > EPSILON)
    {
        m_last_height = current_height;

        gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) +
                 format_height(m_last_height) + "\n";
    }

    // Emit fill region tags when the ExtrusionAttributes carry fill data
    if (path_attr.region_area_mm2 > 0.0f && std::abs(m_last_region_area - path_attr.region_area_mm2) > 0.001f)
    {
        m_last_region_area = path_attr.region_area_mm2;
        gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Region_Area) +
                 float_to_string_decimal_point(m_last_region_area) + "\n";
    }
    if (path_attr.fill_pattern >= 0 && m_last_fill_pattern != path_attr.fill_pattern)
    {
        m_last_fill_pattern = path_attr.fill_pattern;
        gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Fill_Pattern) +
                 std::to_string(m_last_fill_pattern) + "\n";
    }

    std::string cooling_marker_setspeed_comments;
    if (m_enable_cooling_markers)
    {
        if (path_attr.role.is_bridge() && emit_modifiers.emit_bridge_fan_start)
        {
            // An external overhang perimeter's region is marked apart so the cooling buffer reads that
            // wall kind's spin-up flag
            gcode += is_external_overhang_perimeter(path_attr.role) ? ";_BRIDGE_FAN_START_EXT\n"
                                                                    : ";_BRIDGE_FAN_START\n";
        }
        else if (!path_attr.role.is_bridge())
        {
            cooling_marker_setspeed_comments = ";_EXTRUDE_SET_SPEED";
        }

        if (path_attr.role.is_external_perimeter())
        {
            cooling_marker_setspeed_comments += ";_EXTERNAL_PERIMETER";
        }
        else if (path_attr.role.is_perimeter())
        {
            assert(path_attr.perimeter_index.has_value());
            if (path_attr.perimeter_index.has_value())
            {
                cooling_marker_setspeed_comments += ";_INTERNAL_PERIMETER" + std::to_string(*path_attr.perimeter_index);
            }
        }
    }

    // F is mm per minute.
    // If this is an interlocking perimeter with flow multipliers, adjust the initial speed
    if (path_attr.role == ExtrusionRole::InterlockingPerimeter && segment_flow_multipliers.size() > 1)
    {
        // Use the first segment's flow multiplier to set initial speed (round to avoid decimal feedrates)
        double initial_speed_factor = 1.0 / segment_flow_multipliers[1];
        F = std::round(speed * 60.0 * initial_speed_factor);
    }
    // If the first emitted segment is over a bridge zone, use over_bridge_speed from the start
    if (over_bridge_speed_value > 0 && segment_over_bridge.size() > 1 && segment_over_bridge[1])
        F = std::round(over_bridge_speed_value * 60.0);
    inject_feedrate(gcode, m_writer.set_speed(F, flow_held ? "flow hold" : "", cooling_marker_setspeed_comments));

    if (dynamic_print_and_fan_speeds.fan_speed >= 0 && !EXTRUDER_CONFIG(enable_manual_fan_speeds))
    {
        const int fan_speed = int(dynamic_print_and_fan_speeds.fan_speed);
        // The CoolingBuffer gives a bridge region with no marker of its own the bridge infill fan, so the
        // request is stated again where a bridge region opens even when it did not change.
        const bool bridge_region_start = m_enable_cooling_markers && path_attr.role.is_bridge() &&
                                         emit_modifiers.emit_bridge_fan_start;
        const bool unchanged = m_current_dynamic_fan_speed.has_value() &&
                               int(*m_current_dynamic_fan_speed) == fan_speed;
        if (!unchanged || bridge_region_start)
        {
            if (unchanged)
                DBG_COUNT("FAN_BRIDGE_MARKER_RESTATED");
            m_current_dynamic_fan_speed = fan_speed;
            gcode += ";_SET_FAN_SPEED" + std::to_string(fan_speed) + "\n";
        }
    }
    else if (m_current_dynamic_fan_speed.has_value() && dynamic_print_and_fan_speeds.fan_speed < 0)
    {
        m_current_dynamic_fan_speed.reset();
        gcode += ";_RESET_FAN_SPEED\n";
    }

    // When not using manual fan speeds and not using dynamic fan speeds,
    // overhang perimeters should still use their dedicated fan speed setting
    // (separate from bridge_fan_speed which is used for bridge infill)
    // Note: Always emit for overhang perimeters - CoolingBuffer resets between bridge regions
    // via _BRIDGE_FAN_END, so we need to emit again for each new overhang region
    if (m_enable_cooling_markers && !EXTRUDER_CONFIG(enable_manual_fan_speeds) &&
        dynamic_print_and_fan_speeds.fan_speed < 0)
    {
        // An overhang perimeter takes its wall kind's row; serpentine overhang takes the overhang
        // perimeter row for auto cooling.
        if (const ConfigOptionInts *overhang_row = auto_cooling_overhang_fan_row(m_config, path_attr.role);
            overhang_row != nullptr)
        {
            int overhang_fan_speed = overhang_row->get_at(m_writer.extruder()->id());
            gcode += ";_SET_FAN_SPEED" + std::to_string(overhang_fan_speed) + "\n";
        }
    }

    if (m_enable_cooling_markers && EXTRUDER_CONFIG(enable_manual_fan_speeds))
    {
        // Manual fan speeds enabled - use per-feature fan speeds
        int manual_fan_speed = 0;
        GCodeExtrusionRole gcode_role = extrusion_role_to_gcode_extrusion_role(path_attr.role);

        switch (gcode_role)
        {
        case GCodeExtrusionRole::Perimeter:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_perimeter);
            break;
        case GCodeExtrusionRole::ExternalPerimeter:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_external_perimeter);
            break;
        case GCodeExtrusionRole::OverhangPerimeter:
            manual_fan_speed = overhang_perimeter_fan_row(m_config, path_attr.role).get_at(m_writer.extruder()->id());
            break;
        case GCodeExtrusionRole::InterlockingPerimeter:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_interlocking_perimeter);
            break;
        case GCodeExtrusionRole::Serpentine:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_serpentine);
            break;
        case GCodeExtrusionRole::SerpentineOverhang:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_serpentine_overhang);
            break;
        case GCodeExtrusionRole::InternalInfill:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_internal_infill);
            break;
        case GCodeExtrusionRole::SolidInfill:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_solid_infill);
            break;
        case GCodeExtrusionRole::TopSolidInfill:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_top_solid_infill);
            break;
        case GCodeExtrusionRole::Ironing:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_ironing);
            break;
        case GCodeExtrusionRole::BridgeInfill:
            manual_fan_speed = EXTRUDER_CONFIG(bridge_fan_speed);
            break;
        case GCodeExtrusionRole::Skirt:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_skirt);
            break;
        case GCodeExtrusionRole::SupportMaterial:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_support_material);
            break;
        case GCodeExtrusionRole::SupportMaterialInterface:
            manual_fan_speed = EXTRUDER_CONFIG(manual_fan_speed_support_interface);
            break;
        default:
            break;
        }

        // Emit the marker when the fan speed changed, and where a bridge region opens: the CoolingBuffer gives a
        // bridge region with no marker of its own the bridge infill fan.
        const bool bridge_region_start = m_enable_cooling_markers && path_attr.role.is_bridge() &&
                                         emit_modifiers.emit_bridge_fan_start;
        const bool unchanged = m_current_manual_fan_speed.has_value() &&
                               m_current_manual_fan_speed.value() == manual_fan_speed;
        if (!unchanged || bridge_region_start)
        {
            if (unchanged)
                DBG_COUNT("FAN_BRIDGE_MARKER_RESTATED");
            m_current_manual_fan_speed = manual_fan_speed;
            gcode += ";_SET_FAN_SPEED" + std::to_string(manual_fan_speed) + "\n";
        }
    }

    std::string comment;
    if (m_config.gcode_comments)
    {
        comment = description;
        comment += description_bridge;
    }
    // The limit every piece of an interlocking perimeter is held to
    const double interlocking_max_flow = region_max_volumetric_flow(m_config, m_writer.extruder()->id());
    Vec2d prev_exact = this->point_to_gcode(path.front().point);
    Vec2d prev = GCodeFormatter::quantize(prev_exact);
    auto it = path.begin();
    auto end = path.end();
    size_t segment_index = 0;
    for (++it; it != end; ++it, ++segment_index)
    {
        Vec2d p_exact = this->point_to_gcode(it->point);
        Vec2d p = GCodeFormatter::quantize(p_exact);
        //assert(p != prev);
        if (p != prev)
        {
            // For segment splitting: apply flow multiplier specific to this segment
            double segment_e_per_mm = e_per_mm;
            size_t dest_index = segment_index + 1; // Index of destination point for this segment
            if (!segment_flow_multipliers.empty() && dest_index < segment_flow_multipliers.size())
            {
                segment_e_per_mm *= segment_flow_multipliers[dest_index];

                // Update width/height metadata when flow changes (for segment splitting).
                // Skip if this segment has boundary crossings - the sub-segment code
                // will emit its own comments to avoid stale values before the G1 move.
                const bool has_crossings_here = !segment_boundary_crossings.empty() &&
                                                path_attr.role == ExtrusionRole::InterlockingPerimeter &&
                                                dest_index < segment_boundary_crossings.size() &&
                                                !segment_boundary_crossings[dest_index].empty();

                if (dest_index < segment_width_scales.size() && dest_index < segment_height_scales.size() &&
                    !has_crossings_here)
                {
                    float new_width = base_width * segment_width_scales[dest_index];
                    float new_height = base_height * segment_height_scales[dest_index];

                    if (std::abs(m_last_width - new_width) > EPSILON)
                    {
                        m_last_width = new_width;
                        gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Width) +
                                 format_width(m_last_width) + "\n";
                    }
                    if (std::abs(m_last_height - new_height) > EPSILON)
                    {
                        m_last_height = new_height;
                        gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) +
                                 format_height(m_last_height) + "\n";
                    }

                    // For interlocking perimeters, emit comments showing flow and speed adjustments
                    if (path_attr.role == ExtrusionRole::InterlockingPerimeter &&
                        dest_index < segment_flow_multipliers.size())
                    {
                        double flow_multiplier = segment_flow_multipliers[dest_index];
                        if (std::abs(m_last_interlocking_flow_multiplier - flow_multiplier) > 0.001)
                        {
                            m_last_interlocking_flow_multiplier = flow_multiplier;
                            double extrusion_percent = flow_multiplier * 100.0;
                            double feedrate_percent = 100.0 / flow_multiplier;
                            char buf[128];
                            sprintf(buf, ";Interlocking: E%.0f%% F%.1f%%\n", extrusion_percent, feedrate_percent);
                            gcode += buf;
                        }
                    }

                    // When over-extruding, reduce speed proportionally to maintain mm^3/s
                    if (path_attr.role == ExtrusionRole::InterlockingPerimeter &&
                        dest_index < segment_flow_multipliers.size())
                    {
                        // The base speed already carries the max print speed ceiling
                        const double segment_F = interlocking_piece_feedrate(speed,
                                                                             segment_flow_multipliers[dest_index],
                                                                             new_width, new_height,
                                                                             interlocking_max_flow);

                        // Only emit speed change if it's different from current speed
                        if (std::abs(F - segment_F) > 0.1)
                        {
                            inject_feedrate(gcode, m_writer.set_speed(segment_F, "", ""));
                            F = segment_F; // Update current F for comparison
                        }
                    }
                }
            }

            // Center of the radius to be emitted into the G-code: Either by radius or by center offset.
            double radius = 0;
            Vec2d ij;
            if (it->radius != 0)
            {
                // Extrude an arc.
                radius = unscaled<double>(it->radius);
                {
                    // Calculate quantized IJ circle center offset.
                    ij = GCodeFormatter::quantize(
                        Vec2d(Geometry::ArcWelder::arc_center(prev_exact.cast<double>(), p_exact.cast<double>(),
                                                              double(radius), it->ccw()) -
                              prev));
                    if (ij == Vec2d::Zero())
                        // Don't extrude a degenerated circle.
                        radius = 0;
                }
            }
            if (radius == 0)
            {
                // Extrude line segment.
                if (const double line_length = (p - prev).norm(); line_length > 0)
                {
                    // Check if this segment has any boundary crossings
                    bool has_boundary_crossings = !segment_boundary_crossings.empty() &&
                                                  dest_index < segment_boundary_crossings.size() &&
                                                  !segment_boundary_crossings[dest_index].empty();

                    if (has_boundary_crossings && path_attr.role == ExtrusionRole::InterlockingPerimeter)
                    {
                        // Split the segment at each boundary crossing point
                        const auto &crossings = segment_boundary_crossings[dest_index];

                        // Determine the initial state (before first crossing)
                        // If first crossing goes TO interlocking, we start NOT over interlocking
                        bool current_over_interlocking = !crossings[0].over_interlocking;

                        Vec2d segment_start = prev;

                        // Helper to emit a sub-segment
                        auto emit_subsegment =
                            [&](Vec2d from, Vec2d to, bool over_interlocking, const std::string &subseg_comment)
                        {
                            double subseg_length = (to - from).norm();
                            if (subseg_length <= 0)
                                return;

                            // The over_interlocking flag already encodes the composite state
                            // (in zone below AND above) from the boundary detection.
                            bool apply_elevated_flow = over_interlocking;
                            double flow = apply_elevated_flow ? base_over_extrusion_multiplier : 1.0;
                            double scale = apply_elevated_flow ? std::sqrt(flow) : 1.0;
                            float width = base_width * scale;
                            float height = base_height * scale;
                            double subseg_e_per_mm = e_per_mm * flow;

                            // Emit width/height if changed
                            if (std::abs(m_last_width - width) > EPSILON)
                            {
                                m_last_width = width;
                                gcode += std::string(";") + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Width) +
                                         format_width(m_last_width) + "\n";
                            }
                            if (std::abs(m_last_height - height) > EPSILON)
                            {
                                m_last_height = height;
                                gcode += std::string(";") +
                                         GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) +
                                         format_height(m_last_height) + "\n";
                            }

                            // Emit interlocking comment if changed
                            if (std::abs(m_last_interlocking_flow_multiplier - flow) > 0.001)
                            {
                                m_last_interlocking_flow_multiplier = flow;
                                double extrusion_percent = flow * 100.0;
                                double feedrate_percent = 100.0 / flow;
                                char buf[128];
                                sprintf(buf, ";Interlocking: E%.0f%% F%.1f%%\n", extrusion_percent, feedrate_percent);
                                gcode += buf;
                            }

                            // Emit speed if changed: the piece's feed by the rule of an unsplit segment
                            const double subseg_F = interlocking_piece_feedrate(speed, flow, width, height,
                                                                                interlocking_max_flow);
                            if (subseg_F < interlocking_piece_feedrate(speed, flow, width, height, 0.))
                                DBG_COUNT("IL_SUBSEGMENT_FLOW_CAPPED");
                            if (std::abs(F - subseg_F) > 0.1)
                            {
                                inject_feedrate(gcode, m_writer.set_speed(subseg_F, "", ""));
                                F = subseg_F;
                            }

                            // Emit the move
                            Vec2d to_quantized = GCodeFormatter::quantize(to);
                            double extrusion = subseg_e_per_mm * subseg_length * it->e_fraction;
                            gcode += m_writer.extrude_to_xy(to_quantized, extrusion, subseg_comment);
                        };

                        // Process each crossing
                        for (size_t c = 0; c < crossings.size(); ++c)
                        {
                            double crossing_frac = crossings[c].fraction;
                            Vec2d crossing_pt = prev + crossing_frac * (p - prev);

                            // Emit sub-segment from current position to crossing point
                            emit_subsegment(segment_start, crossing_pt, current_over_interlocking, "to boundary");

                            // Update state for next sub-segment
                            segment_start = crossing_pt;
                            current_over_interlocking = crossings[c].over_interlocking;
                        }

                        // Emit final sub-segment from last crossing to end
                        emit_subsegment(segment_start, p, current_over_interlocking, comment);
                    }
                    else
                    {
                        // No boundary crossing - emit single segment as before

                        // Apply over-bridge speed for segments fully inside bridge zone
                        if (over_bridge_speed_value > 0 && !segment_over_bridge.empty() &&
                            dest_index < segment_over_bridge.size() && segment_over_bridge[dest_index])
                        {
                            double bridge_F = std::round(over_bridge_speed_value * 60.0);
                            if (std::abs(F - bridge_F) > 0.1)
                            {
                                inject_feedrate(gcode, m_writer.set_speed(bridge_F, "", ""));
                                F = bridge_F;
                            }
                        }
                        else if (over_bridge_speed_value > 0 && !segment_over_bridge.empty() &&
                                 dest_index < segment_over_bridge.size() && !segment_over_bridge[dest_index])
                        {
                            // Segment left bridge zone (no crossing detected), restore original speed
                            double original_F = std::round(speed * 60.0);
                            if (std::abs(F - original_F) > 0.1)
                            {
                                inject_feedrate(gcode, m_writer.set_speed(original_F, "", ""));
                                F = original_F;
                            }
                        }

                        double extrusion_amount{segment_e_per_mm * line_length * it->e_fraction};
                        if (it->height_fraction < 1.0 || std::prev(it)->height_fraction < 1.0)
                        {
                            const Vec3d destination{
                                to_3d(p, this->m_last_layer_z + (it->height_fraction - 1) * m_last_height)};
                            gcode += m_writer.extrude_to_xyz(destination, extrusion_amount);
                        }
                        else
                        {
                            gcode += m_writer.extrude_to_xy(p, extrusion_amount, comment);
                        }
                    }
                }
            }
            else
            {
                double angle = Geometry::ArcWelder::arc_angle(prev.cast<double>(), p.cast<double>(), double(radius));
                assert(angle > 0);
                const double line_length = angle * std::abs(radius);
                const double dE = segment_e_per_mm * line_length;
                assert(dE > 0);
                gcode += m_writer.extrude_to_xy_G2G3IJ(p, ij, it->ccw(), dE, comment);
            }
            prev = p;
            prev_exact = p_exact;
        }
    }

    if (m_enable_cooling_markers)
    {
        if (path_attr.role.is_bridge() && emit_modifiers.emit_bridge_fan_end)
        {
            gcode += ";_BRIDGE_FAN_END\n";
            // The CoolingBuffer returns the fan to the layer's speed here, so the next path states its request again
            m_current_dynamic_fan_speed.reset();
        }
        else if (!path_attr.role.is_bridge())
        {
            gcode += ";_EXTRUDE_END\n";
        }
    }

    if (m_current_dynamic_fan_speed.has_value() && emit_modifiers.emit_fan_speed_reset)
    {
        m_current_dynamic_fan_speed.reset();
        gcode += ";_RESET_FAN_SPEED\n";
    }

    this->last_position = path.back().point;
    return gcode;
}

std::string GCodeGenerator::generate_travel_gcode(const Points3 &travel, const std::string &comment,
                                                  const std::function<std::string()> &insert_gcode,
                                                  const EnforceFirstZ enforce_first_z,
                                                  const std::function<bool()> &use_short_distance_acceleration)
{
    if (travel.empty())
    {
        return "";
    }

    const unsigned travel_acceleration = static_cast<unsigned>(m_config.travel_acceleration.value + 0.5);
    const unsigned travel_short_distance_acceleration = static_cast<unsigned>(
        m_config.travel_short_distance_acceleration.value + 0.5);

    std::string gcode;
    // Generate G-code for the travel move.
    // Use G1 because we rely on paths being straight (G0 may make round paths).
    gcode += this->m_writer.set_travel_acceleration(
        use_short_distance_acceleration() ? travel_short_distance_acceleration : travel_acceleration);

    bool already_inserted{false};
    for (std::size_t i{0}; i < travel.size(); ++i)
    {
        const Vec3crd &point{travel[i]};
        const Vec3d gcode_point{this->point_to_gcode(point)};

        if (travel.size() - i <= 2 && !already_inserted)
        {
            gcode += insert_gcode();
            already_inserted = true;
        }

        if (enforce_first_z == EnforceFirstZ::True && i == 0)
        {
            if (std::abs(gcode_point.x() - m_writer.get_position().x()) < GCodeFormatter::XYZ_EPSILON &&
                std::abs(gcode_point.y() - m_writer.get_position().y()) < GCodeFormatter::XYZ_EPSILON)
            {
                gcode += this->m_writer.travel_to_z_force(gcode_point.z(), comment);
            }
            else
            {
                gcode += this->m_writer.travel_to_xyz_force(gcode_point, comment);
            }
        }
        else
        {
            gcode += this->m_writer.travel_to_xyz(gcode_point, comment);
        }

        this->last_position = point.head<2>();
    }

    // This is mainly for parts of the G-code export that don't take into account that travel acceleration could change during printing.
    // Those parts of the G-code export always use the travel acceleration that was set last.
    if (use_short_distance_acceleration() && travel_short_distance_acceleration != travel_acceleration)
    {
        gcode += this->m_writer.set_travel_acceleration(travel_acceleration);
    }

    if (!GCodeWriter::supports_separate_travel_acceleration(config().gcode_flavor))
    {
        // These flavors carry one acceleration value for print and travel, so re-assert the
        // travel value before the next move.
        gcode += this->m_writer.set_travel_acceleration(travel_acceleration);
    }

    return gcode;
}

bool GCodeGenerator::needs_retraction(const Polyline &travel, ExtrusionRole role)
{
    if (!m_writer.extruder() || travel.length() < scale_(EXTRUDER_CONFIG(retract_before_travel)))
    {
        // skip retraction if the move is shorter than the configured threshold
        return false;
    }

    if (role == ExtrusionRole::SupportMaterial)
        if (const SupportLayer *support_layer = dynamic_cast<const SupportLayer *>(m_layer);
            support_layer != nullptr && !support_layer->support_islands_bboxes.empty())
        {
            BoundingBox bbox_travel = get_extents(travel);
            Polylines trimmed;
            bool trimmed_initialized = false;
            for (const BoundingBox &bbox : support_layer->support_islands_bboxes)
                if (bbox.overlap(bbox_travel))
                {
                    const auto &island =
                        support_layer->support_islands[&bbox - support_layer->support_islands_bboxes.data()];
                    trimmed = trimmed_initialized ? diff_pl(trimmed, island) : diff_pl(travel, island);
                    trimmed_initialized = true;
                    if (trimmed.empty())
                        // skip retraction if this is a travel move inside a support material island
                        // Travel that stays inside a support island prints no retraction at any
                        // length, so a wide island can ooze into the next extrusion.
                        return false;
                    // Not sure whether updating the boudning box isn't too expensive.
                    //bbox_travel = get_extents(trimmed);
                }
        }

    if (m_config.only_retract_when_crossing_perimeters && m_layer != nullptr && m_config.fill_density.value > 0 &&
        m_retract_when_crossing_perimeters.travel_inside_internal_regions(*m_layer, travel))
        // Skip retraction if travel is contained in an internal slice *and*
        // internal infill is enabled (so that stringing is entirely not visible).
        return false;

    // retract if only_retract_when_crossing_perimeters is disabled or doesn't apply
    return true;
}

Polyline GCodeGenerator::generate_travel_xy_path(const Point &start_point, const Point &end_point,
                                                 const bool needs_retraction, bool &could_be_wipe_disabled)
{
    const Point scaled_origin{scaled(this->origin())};
    const bool avoid_crossing_perimeters = (this->m_config.avoid_crossing_perimeters &&
                                            !this->m_avoid_crossing_perimeters.disabled_once());

    Polyline xy_path{start_point, end_point};
    if (m_config.avoid_crossing_curled_overhangs)
    {
        if (avoid_crossing_perimeters)
        {
            BOOST_LOG_TRIVIAL(warning)
                << "Option >avoid crossing curled overhangs< is not compatible with avoid crossing perimeters and it will be ignored!";
        }
        else
        {
            xy_path = this->m_avoid_crossing_curled_overhangs.find_path(start_point + scaled_origin,
                                                                        end_point + scaled_origin);
            xy_path.translate(-scaled_origin);
        }
    }

    // if a retraction would be needed, try to use avoid_crossing_perimeters to plan a
    // multi-hop travel path inside the configuration space
    if (needs_retraction && avoid_crossing_perimeters)
    {
        xy_path = this->m_avoid_crossing_perimeters.travel_to(*this, end_point, &could_be_wipe_disabled);
    }

    return xy_path;
}

// This method accepts &point in print coordinates.
std::string GCodeGenerator::travel_to(const Vec3crd &start_point, const Vec3crd &end_point, ExtrusionRole role,
                                      const std::string &comment, const std::function<std::string()> &insert_gcode,
                                      const GCodeGenerator::EnforceFirstZ enforce_first_z)
{
    const double initial_elevation{unscaled(start_point.z())};

    // check whether a straight travel move would need retraction

    bool could_be_wipe_disabled{false};
    bool needs_retraction = this->needs_retraction(Polyline{start_point.head<2>(), end_point.head<2>()}, role);

    Polyline xy_path{
        generate_travel_xy_path(start_point.head<2>(), end_point.head<2>(), needs_retraction, could_be_wipe_disabled)};

    needs_retraction = this->needs_retraction(xy_path, role);

    std::string wipe_retract_gcode{};
    if (needs_retraction)
    {
        if (could_be_wipe_disabled)
        {
            m_wipe.reset_path();
        }

        Point position_before_wipe{*this->last_position};
        wipe_retract_gcode = this->retract_and_wipe();

        if (*this->last_position != position_before_wipe)
        {
            xy_path = generate_travel_xy_path(*this->last_position, end_point.head<2>(), needs_retraction,
                                              could_be_wipe_disabled);
        }
    }
    else
    {
        m_wipe.reset_path();
    }

    this->m_avoid_crossing_perimeters.reset_once_modifiers();

    const unsigned extruder_id = this->m_writer.extruder()->id();
    const bool retracts = extruder_retracts(this->m_config,
                                            this->banded(CalibrationStateId::RetractionLength,
                                                         this->m_config.retract_length.get_at(extruder_id)));
    bool can_be_flat{!needs_retraction || !retracts};
    // On a layer in a band of a calibration test that sets the retraction by band, the move to the layer's first point
    // lifts as a retracting travel does wherever Retract on layer change retracted at the layer change, however short
    // the move. The first layer and a base's layers under the first band travel as any print does.
    const bool layer_change_lift = can_be_flat && retracts && m_calibration_state.has_value() &&
                                   m_calibration_state->in_band() && enforce_first_z == EnforceFirstZ::True &&
                                   this->m_config.retract_layer_change.get_at(extruder_id);
    if (layer_change_lift)
        can_be_flat = false;

    const double upper_limit = this->m_config.retract_lift_below.get_at(extruder_id);
    const double lower_limit = this->m_config.retract_lift_above.get_at(extruder_id);
    if ((lower_limit > 0 && initial_elevation < lower_limit) || (upper_limit > 0 && initial_elevation > upper_limit))
    {
        can_be_flat = true;
    }
    if (layer_change_lift && !can_be_flat)
        DBG_COUNT("CAL_LAYER_CHANGE_LIFT");

    Points3 travel = (can_be_flat ? GCode::Impl::Travels::generate_flat_travel(xy_path.points, initial_elevation)
                                  : GCode::Impl::Travels::generate_travel_to_extrusion(xy_path, m_config, extruder_id,
                                                                                       initial_elevation,
                                                                                       m_travel_obstacle_tracker,
                                                                                       scaled(m_origin)));
    if (this->config().scarf_seam_placement != ScarfSeamPlacement::nowhere &&
        role == ExtrusionRole::ExternalPerimeter && can_be_flat && travel.size() == 2 && scaled(2.0) > xy_path.length())
    {
        // Go directly to the outter perimeter.
        travel.pop_back();
    }
    travel.emplace_back(end_point);

    if (this->config().travel_short_distance_acceleration > 0.)
    {
        return wipe_retract_gcode +
               generate_travel_gcode(travel, comment, insert_gcode, enforce_first_z,
                                     [&]()
                                     {
                                         return role.is_external_perimeter() &&
                                                xy_path.length() <
                                                    scaled<double>(EXTRUDER_CONFIG(retract_before_travel));
                                     });
    }

    return wipe_retract_gcode + generate_travel_gcode(travel, comment, insert_gcode, enforce_first_z);
}

std::string GCodeGenerator::retract_and_wipe(bool toolchange, bool reset_e)
{
    std::string gcode;

    if (m_writer.extruder() == nullptr)
        return gcode;

    // Wipe if: "wipe while retracting" is enabled OR wipe_length > 0 (pure wipe)
    const bool do_wipe = (EXTRUDER_CONFIG(wipe) || EXTRUDER_CONFIG(wipe_length) > 0) && m_wipe.has_path();
    if (do_wipe)
    {
        // Only do partial retract before wipe if "wipe while retracting" is on (not for pure wipe or firmware retraction)
        if (EXTRUDER_CONFIG(wipe) && !m_config.use_firmware_retraction.value)
            gcode += toolchange ? m_writer.retract_for_toolchange(true) : m_writer.retract(true);
        gcode += m_wipe.wipe(*this, toolchange);
    }

    /*  The parent class will decide whether we need to perform an actual retraction
        (the extruder might be already retracted fully or partially). We call these
        methods even if we performed wipe, since this will ensure the entire retraction
        length is honored in case wipe path was too short.  */
    gcode += toolchange ? m_writer.retract_for_toolchange() : m_writer.retract();

    if (reset_e)
    {
        gcode += m_writer.reset_e();
    }

    return gcode;
}

std::string GCodeGenerator::set_extruder(unsigned int extruder_id, double print_z)
{
    if (!m_writer.need_toolchange(extruder_id))
        return "";

    // if we are running a single-extruder setup, just set the extruder and return nothing
    if (!m_writer.multiple_extruders)
    {
        this->placeholder_parser().set("current_extruder", extruder_id);

        std::string gcode;
        // Append the filament start G-code.
        const std::string &start_filament_gcode = m_config.start_filament_gcode.get_at(extruder_id);
        if (!start_filament_gcode.empty())
        {
            // Process the start_filament_gcode for the filament.
            DynamicConfig config;
            config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
            config.set_key_value("layer_z",
                                 new ConfigOptionFloat(this->writer().get_position().z() - this->total_z_offset()));
            config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(int(extruder_id)));
            gcode += this->placeholder_parser_process("start_filament_gcode", start_filament_gcode, extruder_id,
                                                      &config);
            check_add_eol(gcode);
        }
        // Emit pressure advance command if enabled for this filament
        if (m_config.filament_enable_pressure_advance.get_at(extruder_id))
            gcode += m_writer.set_pressure_advance(m_config.filament_pressure_advance.get_at(extruder_id), extruder_id);
        gcode += m_writer.toolchange(extruder_id);
        return gcode;
    }

    std::string gcode{};
    if (!this->m_config.complete_objects.value)
    {
        gcode += this->m_label_objects.maybe_stop_instance();
    }

    // prepend retraction on the current extruder
    gcode += this->retract_and_wipe(true);

    // Always reset the extrusion path, even if the tool change retract is set to zero.
    m_wipe.reset_path();

    if (m_writer.extruder() != nullptr)
    {
        // Process the custom end_filament_gcode.
        unsigned int old_extruder_id = m_writer.extruder()->id();
        const std::string &end_filament_gcode = m_config.end_filament_gcode.get_at(old_extruder_id);
        if (!end_filament_gcode.empty())
        {
            DynamicConfig config;
            config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
            config.set_key_value("layer_z",
                                 new ConfigOptionFloat(m_writer.get_position().z() - this->total_z_offset()));
            config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(int(old_extruder_id)));
            gcode += placeholder_parser_process("end_filament_gcode", end_filament_gcode, old_extruder_id, &config);
            check_add_eol(gcode);
        }
    }

    // If ooze prevention is enabled, set current extruder to the standby temperature.
    if (m_ooze_prevention.enable && m_writer.extruder() != nullptr)
        gcode += m_ooze_prevention.pre_toolchange(*this);

    const std::string &toolchange_gcode = m_config.toolchange_gcode.value;
    std::string toolchange_gcode_parsed;

    // Process the custom toolchange_gcode. If it is empty, insert just a Tn command.
    if (!toolchange_gcode.empty())
    {
        DynamicConfig config;
        config.set_key_value("previous_extruder",
                             new ConfigOptionInt(
                                 (int) (m_writer.extruder() != nullptr ? m_writer.extruder()->id() : -1)));
        config.set_key_value("next_extruder", new ConfigOptionInt((int) extruder_id));
        config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
        config.set_key_value("layer_z", new ConfigOptionFloat(print_z));
        config.set_key_value("toolchange_z", new ConfigOptionFloat(print_z));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        toolchange_gcode_parsed = placeholder_parser_process("toolchange_gcode", toolchange_gcode, extruder_id,
                                                             &config);
        gcode += toolchange_gcode_parsed;
        check_add_eol(gcode);
    }

    // We inform the writer about what is happening, but we may not use the resulting gcode.
    std::string toolchange_command = m_writer.toolchange(extruder_id);
    if (!custom_gcode_changes_tool(toolchange_gcode_parsed, m_writer.toolchange_prefix(), extruder_id))
        gcode += toolchange_command;
    else
    {
        // user provided his own toolchange gcode, no need to do anything
    }

    // Set the temperature if the wipe tower didn't (not needed for non-single extruder MM)
    if (m_config.single_extruder_multi_material && !m_config.wipe_tower)
    {
        int temp = (m_layer_index <= 0 ? m_config.first_layer_temperature.get_at(extruder_id)
                                       : m_config.temperature.get_at(extruder_id));

        gcode += m_writer.set_temperature(temp, false);
    }

    this->placeholder_parser().set("current_extruder", extruder_id);

    // Append the filament start G-code.
    const std::string &start_filament_gcode = m_config.start_filament_gcode.get_at(extruder_id);
    if (!start_filament_gcode.empty())
    {
        // Process the start_filament_gcode for the new filament.
        DynamicConfig config;
        config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
        config.set_key_value("layer_z",
                             new ConfigOptionFloat(this->writer().get_position().z() - this->total_z_offset()));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        config.set_key_value("filament_extruder_id", new ConfigOptionInt(int(extruder_id)));
        gcode += this->placeholder_parser_process("start_filament_gcode", start_filament_gcode, extruder_id, &config);
        check_add_eol(gcode);
    }
    // Emit pressure advance command if enabled for this filament
    if (m_config.filament_enable_pressure_advance.get_at(extruder_id))
        gcode += m_writer.set_pressure_advance(m_config.filament_pressure_advance.get_at(extruder_id), extruder_id);

    // Set the new extruder to the operating temperature.
    if (m_ooze_prevention.enable)
        gcode += m_ooze_prevention.post_toolchange(*this);

    // The position is now known after the tool change.
    this->last_position = std::nullopt;

    return gcode;
}

// convert a model-space scaled point into G-code coordinates
Point GCodeGenerator::gcode_to_point(const Vec2d &point) const
{
    Vec2d pt = point - m_origin;
    if (const Extruder *extruder = m_writer.extruder(); extruder)
        // This function may be called at the very start from toolchange G-code when the extruder is not assigned yet.
        pt += m_config.extruder_offset.get_at(extruder->id());
    return scaled<coord_t>(pt);
}

} // namespace Luminary
