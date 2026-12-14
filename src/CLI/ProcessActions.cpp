///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <algorithm>
#include <charconv>
#include <chrono>
// std::abs and std::isfinite of the calibration checker
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <cstring>
#include <iostream>
#include <system_error>
#include <math.h>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/args.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/nowide/iostream.hpp>
#include <boost/nowide/filesystem.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/iostream.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/dll/runtime_symbol_info.hpp>

#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
// resources_dir and rename_file, which this file reached transitively until Slicing.hpp stopped
// carrying the Utils.hpp umbrella.
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/platform/files/FileIO.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include <boost/algorithm/string/split.hpp>
#include "luminary/config/model/Config.hpp"
#include "luminary/config/bed_types/BedTypes.hpp"
#include "luminary/config/nozzles/Nozzles.hpp"
#include "luminary/config/nozzles/TunedNozzles.hpp"
#include "luminary/layer/settings_spec/SettingsSpec.hpp"
#include "luminary/geometry/transform/Geometry.hpp"
#include "luminary/gcode/postprocess/PostProcessor.hpp"
#include "luminary/gcode/interpret/GCodeProcessor.hpp"
// The text an export wrote, which a calibration's run is looked for in
#include "luminary/gcode/interpret/GCodeObject.hpp"
#ifdef PREFLIGHT_PYTHON_PREPROCESSOR
#include "luminary/gcode/scripting/PreProcessor.hpp"
#endif
#include "luminary/model/scene/Model.hpp"
#include "luminary/presets/preset/Preset.hpp"
#include <luminary/arrange/scene/ModelArrange.hpp>
#include "luminary/layer/print/Print.hpp"
#include "luminary/pipeline/validation/SeamGapWarning.hpp"
#include "luminary/format/amf/AMF.hpp"
#include "luminary/format/threemf/3mf.hpp"
#include "luminary/format/mesh/STL.hpp"
#include "luminary/format/mesh/OBJ.hpp"
#include "luminary/io/zip/miniz_extension.hpp"
#include "luminary/io/png/PNGReadWrite.hpp"
#include "luminary/model/beds/MultipleBeds.hpp"
#include "luminary/model/build_volume/BuildVolume.hpp"
// A calibration run's lines, its refusals and the checker of calibration files; the lists of its runs; the sentences of
// a refused run, as the application's notice makes them; the id of a test with its object
#include "luminary/calibration/CalibrationCodes.hpp"
#include "luminary/calibration/CalibrationPlate.hpp"
#include "luminary/calibration/CalibrationRows.hpp"
#include "luminary/calibration/CalibrationRuns.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#if defined(PREFLIGHT_TEST_HOOKS)
// The OrcaSlicer bundle import, which a test hook runs on a data folder's profiles
#include "luminary/presets/app_config/AppConfig.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/presets/orca/OrcaConfigImporter.hpp"
#include "luminary/presets/preset/ProfileIntake.hpp"
#include <nlohmann/json.hpp>
#endif

#include "CLI/CLI.hpp"
#include "CLI/ProfilesSharingUtils.hpp"

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image_resize2.h"

namespace Luminary::CLI
{

static bool has_profile_sharing_action(const Data &cli)
{
    return cli.actions_config.has("query-printer-models") || cli.actions_config.has("query-print-filament-profiles");
}

bool has_full_config_from_profiles(const Data &cli)
{
    const DynamicPrintConfig &input = cli.input_config;
    return !has_profile_sharing_action(cli) &&
           ((input.has("print-profile") && !input.opt_string("print-profile").empty()) ||
            (input.has("material-profile") && !input.option<ConfigOptionStrings>("material-profile")->values.empty()) ||
            (input.has("printer-profile") && !input.opt_string("printer-profile").empty()));
}

bool process_profiles_sharing(const Data &cli)
{
    if (!has_profile_sharing_action(cli))
        return false;

    std::string ret;

    if (cli.actions_config.has("query-printer-models"))
    {
        ret = Luminary::get_json_printer_models();
    }
    else if (cli.actions_config.has("query-print-filament-profiles"))
    {
        if (cli.input_config.has("printer-profile") && !cli.input_config.opt_string("printer-profile").empty())
        {
            const std::string printer_profile = cli.input_config.opt_string("printer-profile");
            ret = Luminary::get_json_print_filament_profiles(printer_profile);
            if (ret.empty())
            {
                boost::nowide::cerr << "query-print-filament-profiles error: Printer profile '" << printer_profile
                                    << "' wasn't found among installed printers." << std::endl
                                    << "Or the request can be wrong." << std::endl;
                return true;
            }
        }
        else
        {
            boost::nowide::cerr
                << "query-print-filament-profiles error: This action requires set 'printer-profile' option"
                << std::endl;
            return true;
        }
    }

    if (ret.empty())
    {
        boost::nowide::cerr << "Wrong request" << std::endl;
        return true;
    }

    // use --output when available

    if (cli.misc_config.has("output"))
    {
        std::string cmdline_param = cli.misc_config.opt_string("output");
        // if we were supplied a directory, use it and append our automatically generated filename
        boost::filesystem::path cmdline_path(cmdline_param);
        boost::filesystem::path proposed_path = boost::filesystem::path(Luminary::resources_dir()) / "out.json";
        if (boost::filesystem::is_directory(cmdline_path))
            proposed_path = (cmdline_path / proposed_path.filename());
        else if (cmdline_path.extension().empty())
            proposed_path = cmdline_path.replace_extension("json");
        else
            proposed_path = cmdline_path;
        const std::string file = proposed_path.string();

        boost::nowide::ofstream c;
        c.open(file, std::ios::out | std::ios::trunc);
        c << ret << std::endl;
        c.close();

        boost::nowide::cout << "Output for your request is written into " << file << std::endl;
    }
    else
        printf("%s", ret.c_str());

    return true;
}

namespace IO
{
enum ExportFormat : int
{
    OBJ,
    STL,
    // SVG,
    TMF,
    Gcode
};
}

static std::string output_filepath(const Model &model, IO::ExportFormat format, const std::string &cmdline_param)
{
    std::string ext;
    switch (format)
    {
    case IO::OBJ:
        ext = ".obj";
        break;
    case IO::STL:
        ext = ".stl";
        break;
    case IO::TMF:
        ext = ".3mf";
        break;
    default:
        assert(false);
        break;
    };
    auto proposed_path = boost::filesystem::path(model.propose_export_file_name_and_path(ext));
    // use --output when available
    if (!cmdline_param.empty())
    {
        // if we were supplied a directory, use it and append our automatically generated filename
        boost::filesystem::path cmdline_path(cmdline_param);
        if (boost::filesystem::is_directory(cmdline_path))
            proposed_path = cmdline_path / proposed_path.filename();
        else
            proposed_path = cmdline_path;
    }
    return proposed_path.string();
}

static bool export_models(std::vector<Model> &models, IO::ExportFormat format, const std::string &cmdline_param)
{
    for (Model &model : models)
    {
        const std::string path = output_filepath(model, format, cmdline_param);
        // A model that carries a calibration is never saved as a project; the project writer refuses it too
        if (format == IO::TMF && model.calibration())
        {
            print_calibration_refusal(CalibrationCause{CalibrationCode::calibration_not_saved, {}});
            return false;
        }
        // A calibration file is never overwritten: the target is tested before the writer opens it
        if (is_calibration_3mf(path))
        {
            print_calibration_refusal(CalibrationCause{CalibrationCode::target_is_calibration_file, {path}});
            return false;
        }
        bool success = false;
        switch (format)
        {
        case IO::OBJ:
            success = Luminary::store_obj(path.c_str(), &model);
            break;
        case IO::STL:
            success = Luminary::store_stl(path.c_str(), &model, true);
            break;
        case IO::TMF:
            success = Luminary::store_3mf(path.c_str(), &model, nullptr, false);
            break;
        default:
            assert(false);
            break;
        }
        if (success)
            std::cout << "File exported to " << path << std::endl;
        else
        {
            std::cerr << "File export to " << path << " failed" << std::endl;
            return false;
        }
    }
    return true;
}

static ThumbnailData resize_and_crop(const std::vector<unsigned char> &data, int width, int height, int width_new,
                                     int height_new)
{
    ThumbnailData th;

    float scale_x = float(width_new) / width;
    float scale_y = float(height_new) / height;
    float scale = std::max(scale_x, scale_y); // Choose the larger scale to fill the box
    int resized_width = int(width * scale);
    int resized_height = int(height * scale);

    std::vector<unsigned char> resized_rgba(resized_width * resized_height * 4);
    stbir_resize_uint8_linear(data.data(), width, height, 4 * width, resized_rgba.data(), resized_width, resized_height,
                              4 * resized_width, STBIR_RGBA);

    th.set(width_new, height_new);
    int crop_x = (resized_width - width_new) / 2;
    int crop_y = (resized_height - height_new) / 2;

    for (int y = 0; y < height_new; ++y)
    {
        std::memcpy(th.pixels.data() + y * width_new * 4,
                    resized_rgba.data() + ((y + crop_y) * resized_width + crop_x) * 4, width_new * 4);
    }
    return th;
}

static std::function<ThumbnailsList(const ThumbnailsParams &)> get_thumbnail_generator_cli(const std::string &filename)
{
    if (boost::iends_with(filename, ".3mf"))
    {
        return [filename](const ThumbnailsParams &params)
        {
            ThumbnailsList list_out;

            mz_zip_archive archive;
            mz_zip_zero_struct(&archive);

            if (!open_zip_reader(&archive, filename))
                return list_out;
            mz_zip_archive_file_stat stat;

            int index = mz_zip_reader_locate_file(&archive, "Metadata/thumbnail.png", nullptr, 0);
            // Every way out after the open closes the reader, so the archive's file is never left open
            if (index < 0 || !mz_zip_reader_file_stat(&archive, index, &stat))
            {
                close_zip_reader(&archive);
                return list_out;
            }
            std::string buffer;
            buffer.resize(int(stat.m_uncomp_size));
            mz_bool res = mz_zip_reader_extract_file_to_mem(&archive, stat.m_filename, buffer.data(),
                                                            (size_t) stat.m_uncomp_size, 0);
            close_zip_reader(&archive);
            if (res == 0)
                return list_out;

            std::vector<unsigned char> data;
            unsigned width = 0;
            unsigned height = 0;
            png::decode_png(buffer, data, width, height);

            {
                // Flip the image vertically so it matches the convention in Thumbnails generator.
                const int row_size = width * 4; // Each pixel is 4 bytes (RGBA)
                std::vector<unsigned char> temp_row(row_size);
                for (unsigned i = 0; i < height / 2; ++i)
                {
                    unsigned char *top_row = &data[i * row_size];
                    unsigned char *bottom_row = &data[(height - i - 1) * row_size];
                    std::copy(bottom_row, bottom_row + row_size, temp_row.begin());
                    std::copy(top_row, top_row + row_size, bottom_row);
                    std::copy(temp_row.begin(), temp_row.end(), top_row);
                }
            }

            for (const Vec2d &size : params.sizes)
            {
                Point isize(size);
                list_out.push_back(resize_and_crop(data, width, height, isize.x(), isize.y()));
            }
            return list_out;
        };
    }

    return [](const ThumbnailsParams &) -> ThumbnailsList
    {
        return {};
    };
}

static void update_instances_outside_state(Model &model, const DynamicPrintConfig &config)
{
    Pointfs bed_shape = dynamic_cast<const ConfigOptionPoints *>(config.option("bed_shape"))->values;
    BuildVolume build_volume(bed_shape, config.opt_float("max_print_height"));
    s_multiple_beds.update_build_volume(BoundingBoxf(bed_shape));
    model.update_print_volume_state(build_volume);
}

// --dump-config-defs: every print option definition as one JSON object per key, so a script can
// generate value tables (toggle every key) without a hand-written list.
static void dump_config_defs()
{
    const auto json_string = [](const std::string &s)
    {
        std::string out = "\"";
        for (const char c : s)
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
                if (static_cast<unsigned char>(c) < 0x20)
                    out += ' ';
                else
                    out += c;
            }
        }
        return out + "\"";
    };
    const auto type_name = [](ConfigOptionType type) -> const char *
    {
        switch (type)
        {
        case coFloat:
            return "float";
        case coFloats:
            return "floats";
        case coInt:
            return "int";
        case coInts:
            return "ints";
        case coString:
            return "string";
        case coStrings:
            return "strings";
        case coPercent:
            return "percent";
        case coPercents:
            return "percents";
        case coFloatOrPercent:
            return "float_or_percent";
        case coFloatsOrPercents:
            return "floats_or_percents";
        case coPoint:
            return "point";
        case coPoints:
            return "points";
        case coPoint3:
            return "point3";
        case coBool:
            return "bool";
        case coBools:
            return "bools";
        case coEnum:
            return "enum";
        default:
            return "other";
        }
    };
    const std::vector<std::string> object_keys = PrintObjectConfig().keys();
    const std::vector<std::string> region_keys = PrintRegionConfig().keys();
    const auto in = [](const std::vector<std::string> &keys, const std::string &key)
    {
        return std::find(keys.begin(), keys.end(), key) != keys.end();
    };
    boost::nowide::cout << "{\n";
    bool first = true;
    for (const auto &[key, def] : print_config_def.options)
    {
        const char *scope = in(object_keys, key) ? "object" : in(region_keys, key) ? "region" : "print";
        boost::nowide::cout << (first ? "" : ",\n") << json_string(key) << ": {\"type\": \"" << type_name(def.type)
                            << "\", \"scope\": \"" << scope << "\", \"default\": "
                            << json_string(def.default_value ? def.default_value->serialize() : std::string())
                            << ", \"min\": " << def.min << ", \"max\": "
                            << def.max
                            // The presentation fields the G-code trailer never carries, so a hash of this
                            // dump gates them: labels, tooltips, category, mode, side text, aliases.
                            << ", \"mode\": " << int(def.mode)
                            << ", \"readonly\": " << (def.readonly ? "true" : "false")
                            << ", \"category\": " << json_string(def.category)
                            << ", \"label\": " << json_string(def.label)
                            << ", \"full_label\": " << json_string(def.full_label)
                            << ", \"tooltip\": " << json_string(def.tooltip)
                            << ", \"sidetext\": " << json_string(def.sidetext) << ", \"aliases\": [";
        for (size_t i = 0; i < def.aliases.size(); ++i)
            boost::nowide::cout << (i ? ", " : "") << json_string(def.aliases[i]);
        boost::nowide::cout << "], \"enum\": [";
        if (def.enum_def && def.enum_def->has_values())
        {
            bool first_value = true;
            for (const std::string &value : def.enum_def->values())
            {
                boost::nowide::cout << (first_value ? "" : ", ") << json_string(value);
                first_value = false;
            }
        }
        boost::nowide::cout << "]}";
        first = false;
    }
    boost::nowide::cout << "\n}\n";
}

// Step names in enum order for the --reslice report.
static const char *const s_print_step_names[psCount] = {"psWipeTower", "psAlertWhenSupportsNeeded", "psSkirtBrim",
                                                        "psGCodeExport"};
static const char *const s_object_step_names[posCount] = {"posSlice",
                                                          "posPerimeters",
                                                          "posPrepareInfill",
                                                          "posBridgeOverInfill",
                                                          "posInfill",
                                                          "posIroning",
                                                          "posSupportSpotsSearch",
                                                          "posSupportMaterial",
                                                          "posEstimateCurledExtrusions",
                                                          "posCalculateOverhangingPerimeters"};

// --reslice diagnostics: a fingerprint of everything Print::apply diffs on the model (instance
// and volume matrices, mesh data, paint and config timestamps), taken before the first apply
// and again after the first export, so a process that mutates the model is named.
static void model_fingerprint(const Model &model, std::map<std::string, uint64_t> &out)
{
    const auto fnv = [](const void *data, size_t size)
    {
        uint64_t h = 1469598103934665603ull;
        const unsigned char *p = static_cast<const unsigned char *>(data);
        for (size_t i = 0; i < size; ++i)
        {
            h ^= p[i];
            h *= 1099511628211ull;
        }
        return h;
    };
    const auto matrix_hash = [&fnv](const Transform3d &m)
    {
        return fnv(m.data(), 16 * sizeof(double));
    };
    size_t object_idx = 0;
    for (const ModelObject *mo : model.objects)
    {
        const std::string o = "object[" + std::to_string(object_idx++) + "].";
        out[o + "origin_translation"] = fnv(mo->origin_translation.data(), 3 * sizeof(double));
        out[o + "layer_height_profile.timestamp"] = mo->layer_height_profile.timestamp();
        size_t instance_idx = 0;
        for (const ModelInstance *mi : mo->instances)
            out[o + "instance[" + std::to_string(instance_idx++) + "].matrix"] = matrix_hash(
                mi->get_transformation().get_matrix());
        size_t volume_idx = 0;
        for (const ModelVolume *mv : mo->volumes)
        {
            const std::string v = o + "volume[" + std::to_string(volume_idx++) + "].";
            out[v + "matrix"] = matrix_hash(mv->get_transformation().get_matrix());
            out[v + "type"] = uint64_t(mv->type());
            const indexed_triangle_set &its = mv->mesh().its;
            out[v + "mesh.vertices"] = fnv(its.vertices.data(), its.vertices.size() * sizeof(its.vertices[0]));
            out[v + "mesh.indices"] = fnv(its.indices.data(), its.indices.size() * sizeof(its.indices[0]));
            out[v + "supported_facets.timestamp"] = mv->supported_facets.timestamp();
            out[v + "seam_facets.timestamp"] = mv->seam_facets.timestamp();
            out[v + "mm_segmentation_facets.timestamp"] = mv->mm_segmentation_facets.timestamp();
            out[v + "fuzzy_skin_facets.timestamp"] = mv->fuzzy_skin_facets.timestamp();
            out[v + "counterbore_bridge_facets.timestamp"] = mv->counterbore_bridge_facets.timestamp();
            out[v + "color_mixing_facets.timestamp"] = mv->color_mixing_facets.timestamp();
        }
    }
}

static void report_model_changes(const std::map<std::string, uint64_t> &before,
                                 const std::map<std::string, uint64_t> &after)
{
    std::string changed;
    for (const auto &[key, value] : after)
    {
        auto it = before.find(key);
        if (it == before.end() || it->second != value)
            changed += ' ' + key;
    }
    for (const auto &[key, value] : before)
        if (after.find(key) == after.end())
            changed += " -" + key;
    boost::nowide::cout << "[RESLICE] model"
                        << (changed.empty() ? " unchanged by the first slice" : " changed:" + changed) << std::endl;
}

namespace
{
// A --reslice delta read without the whole-config upgrades, which then read the config it is laid over
class ResliceDeltaAsRead : public DynamicPrintConfig
{
public:
    void handle_legacy_composite() override {}
};
} // namespace

// --reslice: apply the key = value lines of delta_path on top of print_config to the sliced
// print, print the steps the change invalidated, process again and export next to outfile with
// a .re suffix. The apply, process and export wall times are printed; a fresh slice with the
// same delta must be byte-identical to the re-sliced file.
static bool reslice_with_delta(const std::string &delta_path, const DynamicPrintConfig &print_config, Model &model,
                               Print &fff_print, const std::string &outfile)
{
    using clock = std::chrono::steady_clock;
    const auto ms = [](clock::time_point a, clock::time_point b)
    {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };

    // The delta is a set of overrides of the first slice's config, so a key it does not carry keeps that config's
    // value, as with --load over a project
    ResliceDeltaAsRead delta;
    try
    {
        delta.load(delta_path, ForwardCompatibilitySubstitutionRule::Enable);
        PrintConfigDef::handle_legacy_composite(delta, print_config);
    }
    catch (const std::exception &ex)
    {
        boost::nowide::cerr << "Error while reading reslice config \"" << delta_path << "\": " << ex.what()
                            << std::endl;
        return false;
    }
    DynamicPrintConfig config = print_config;
    config.apply(delta, true);
    // A delta's z_offset with no build plate list of its own is the installed plate's offset, as with --load
    if (apply_z_offset_layer(config, delta))
        DBG_COUNT_LOAD("Z_OFFSET_OVERRIDE_APPLIED");
    config.normalize_fdm();
    // A delta naming the bed type keys must move the resolved offset the engine reads
    resolve_bed_type_into(config, false);
    // A delta naming a nozzle fact or identifier gets its entry in the nozzle list, uncounted
    normalize_nozzles_into(config);
    if (const std::string validity = config.validate(); !validity.empty())
    {
        boost::nowide::cerr << "Error: The reslice configuration is not valid: " << validity << std::endl;
        return false;
    }

    const auto t0 = clock::now();
    MultipleBedsUtils::with_single_bed_model_fff(model, 0,
                                                 [&fff_print, &model, &config]() { fff_print.apply(model, config); });
    const auto t1 = clock::now();

    boost::nowide::cout << "[RESLICE] delta:";
    for (const std::string &key : delta.keys())
        boost::nowide::cout << ' ' << key << '=' << delta.opt_serialize(key);
    boost::nowide::cout << '\n';
    size_t object_idx = 0;
    for (const PrintObject *po : fff_print.objects())
    {
        boost::nowide::cout << "[RESLICE] object " << object_idx++ << " invalidated:";
        for (int step = 0; step < int(posCount); ++step)
            if (!po->is_step_done(PrintObjectStep(step)))
                boost::nowide::cout << ' ' << s_object_step_names[step];
        boost::nowide::cout << '\n';
    }
    boost::nowide::cout << "[RESLICE] print invalidated:";
    for (int step = 0; step < int(psCount); ++step)
        if (!fff_print.is_step_done(PrintStep(step)))
            boost::nowide::cout << ' ' << s_print_step_names[step];
    boost::nowide::cout << std::endl;

    if (const std::string err = fff_print.validate(); !err.empty())
    {
        boost::nowide::cerr << err << std::endl;
        return false;
    }
    fff_print.process();
    const auto t2 = clock::now();

    std::string re_path = outfile;
    if (boost::algorithm::iends_with(re_path, ".gcode"))
        re_path.insert(re_path.size() - 6, ".re");
    else
        re_path += ".re.gcode";
    GCodeProcessorResult result;
    const std::string input_file = fff_print.model().objects.empty() ? ""
                                                                     : fff_print.model().objects.front()->input_file;
    re_path = fff_print.export_gcode(re_path, &result, get_thumbnail_generator_cli(input_file));
    run_post_process_scripts(re_path, fff_print.full_print_config());
    if (result.is_binary_file && result.binary_data.has_value())
    {
        const std::string text_path = re_path + ".tmp";
        boost::filesystem::rename(re_path, text_path);
        GCodeProcessor::write_binary_gcode_from_file(re_path, text_path, *result.binary_data);
        boost::filesystem::remove(text_path);
    }
    const auto t3 = clock::now();

    boost::nowide::cout << "[RESLICE] apply_ms=" << ms(t0, t1) << " process_ms=" << ms(t1, t2)
                        << " export_ms=" << ms(t2, t3) << std::endl;
    boost::nowide::cout << "Reslice result exported to " << re_path << std::endl;
    return true;
}

#ifdef PREFLIGHT_PYTHON_PREPROCESSOR
// The console's Export to Script: hands the export script of the print settings the G-code text file just
// written, under that file's name, as the application does from its Export menu. Returns false, with the
// reason on stderr, when no script is enabled, the script is missing, the file cannot be read or the
// script fails.
static bool export_to_script(const std::string &gcode_path, const DynamicPrintConfig &print_config,
                             double timeout_seconds)
{
    const auto *enabled = print_config.opt<ConfigOptionBool>("export_script_enabled");
    const auto *script = print_config.opt<ConfigOptionString>("export_script");
    if (enabled == nullptr || !enabled->value || script == nullptr || script->value.empty())
    {
        boost::nowide::cerr << "--export-to-script: the print settings enable no export script "
                               "(export_script_enabled, export_script)."
                            << std::endl;
        return false;
    }
    if (!boost::filesystem::exists(script->value))
    {
        boost::nowide::cerr << "--export-to-script: export script not found: " << script->value << std::endl;
        return false;
    }
    std::string text;
    {
        boost::nowide::ifstream in(gcode_path, std::ios::binary);
        if (!in)
        {
            boost::nowide::cerr << "--export-to-script: cannot read " << gcode_path << std::endl;
            return false;
        }
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const ExportScriptResult result = run_export_script(script->value, text,
                                                        boost::filesystem::path(gcode_path).filename().string(), {},
                                                        timeout_seconds);
    if (!result.success)
    {
        boost::nowide::cerr << result.error_message << std::endl;
        return false;
    }
    boost::nowide::cout << "[PP] export script " << boost::filesystem::path(script->value).filename().string()
                        << " completed" << std::endl;
    return true;
}
#endif

// The zero-based extruder indices of a validate warning token "<prefix>i,j,...", empty when the token
// does not start with the prefix; an index that does not parse is skipped
static std::vector<unsigned int> warning_extruders(const std::string &warning, const std::string &prefix)
{
    std::vector<unsigned int> extruders;
    if (!boost::starts_with(warning, prefix))
        return extruders;
    for (size_t begin = prefix.size(); begin <= warning.size();)
    {
        size_t end = warning.find(',', begin);
        if (end == std::string::npos)
            end = warning.size();
        unsigned int extruder = 0;
        const auto [ptr, ec] = std::from_chars(warning.data() + begin, warning.data() + end, extruder);
        begin = end + 1;
        if (ec == std::errc() && ptr == warning.data() + end)
            extruders.push_back(extruder);
    }
    return extruders;
}

void print_calibration_cause(const char *kind, const CalibrationCause &cause)
{
    std::string line = std::string("calibration: ") + kind + ' ' + cause.code;
    for (const std::string &arg : cause.args)
        line += ' ' + arg;
    boost::nowide::cout << line << std::endl;
}

void print_calibration_refusal(const CalibrationCause &cause)
{
    boost::nowide::cerr << cause.code << ": " << calibration_reason_text(cause) << std::endl;
}

void print_calibration_counters()
{
    std::vector<std::pair<std::string, uint64_t>> rows = DbgCounters::inst().values();
    std::sort(rows.begin(), rows.end());
    for (const auto &[name, value] : rows)
        if (value > 0 && boost::algorithm::starts_with(name, "CAL_"))
            boost::nowide::cout << "calibration: counter " << name << ' ' << value << std::endl;
}

// A counter's value; 0 while no site has raised it
static uint64_t calibration_counter(const char *name)
{
    for (const auto &[row, value] : DbgCounters::inst().values())
        if (row == name)
            return value;
    return 0;
}

// The causes that refuse a test: those the print made from it gives, or the test's own when that print gives none.
// A test that lies off the bed is left out of the print made from it, so that print gives no cause; the test's own
// causes are used instead, and each time that happens it is counted.
static std::vector<CalibrationCause> calibration_refusal_causes(const Print &print, const Calibration &calibration)
{
    std::vector<CalibrationCause> causes = print.calibration_causes();
    if (causes.empty() && !calibration.causes().empty())
    {
        DBG_COUNT_LOAD("CAL_CAUSES_FROM_MEMBER");
        return calibration.causes();
    }
    return causes;
}

// What the command line set and the test in force does not use: the build, then each parameter
static std::vector<CalibrationCause> calibration_unused_causes(const Calibration &calibration,
                                                               const DynamicPrintConfig &print_config)
{
    std::vector<CalibrationCause> causes;
    const ConfigOption *flavor_option = print_config.option("gcode_flavor");
    const std::string flavor = flavor_option != nullptr ? flavor_option->serialize() : std::string();
    // The file's entry whose copy is the recipe in force, and how many entries list the printer's flavor; neither
    // for a plain sweep
    const CalibrationRecipeInForce *in_force = nullptr;
    size_t listed = 0;
    for (const CalibrationRecipeInForce &entry : calibration.file().in_force)
    {
        if (entry.recipe == calibration.recipe_ptr())
            in_force = &entry;
        if (flavor_option != nullptr && flavor_option->type() == coEnum &&
            std::find(entry.flavors.begin(), entry.flavors.end(), GCodeFlavor(flavor_option->getInt())) !=
                entry.flavors.end())
            ++listed;
    }
    const std::string &build = calibration.committed().build;
    if (!build.empty() && (in_force == nullptr || in_force->build != build))
        causes.push_back(CalibrationCause{CalibrationCode::build_not_in_force,
                                          {calibration_token(build), calibration_token(flavor)}});
    // A flavor listed more than once has a Firmware cornering choice, and the sentence then names the build in force
    // rather than the firmware
    for (const CalibrationParamValue &param : calibration.committed().params)
        if (!calibration_has_parameter(calibration.recipe(), param.id))
        {
            std::vector<std::string> args = {calibration_token(param.id), calibration_token(flavor)};
            if (listed > 1 && in_force != nullptr)
                args.push_back(calibration_token(in_force->build));
            causes.push_back(CalibrationCause{CalibrationCode::parameter_not_in_force, std::move(args)});
        }
    return causes;
}

// The test a calibration run makes, printed before its actions: the test with its object by the one id a run carries,
// and its values; on a speed sweep that holds its bands the flows of the slowest and the fastest band, the two flow
// fields and the flow limit of the test's print; then its warnings. Every number is a token.
static void print_calibration_test(const Calibration &calibration)
{
    const CalibrationResolved &resolved = calibration.resolved();
    std::string line = "calibration: " + calibration_offering_id(calibration.recipe()) + ' ' +
                       calibration.recipe().version + " extruder " + std::to_string(resolved.extruder + 1) + " bands " +
                       std::to_string(resolved.bands.size()) + " values";
    for (const CalibrationBand &band : resolved.bands)
        line += ' ' + calibration_number_token(band.value);
    boost::nowide::cout << line << std::endl;
    if (resolved.speed_sweep && !resolved.bands.empty())
    {
        // The flow limit the engine wrote for the test's print, "-" where it wrote none
        std::string cap = "-";
        for (const CalibrationPrintOverride &print_override : resolved.print_overrides)
            if (print_override.key == "filament_max_volumetric_flow")
            {
                cap = calibration_number_token(print_override.value);
                break;
            }
        boost::nowide::cout << "calibration: flow " << calibration_number_token(resolved.slowest_flow) << ' '
                            << calibration_number_token(resolved.fastest_flow) << " min "
                            << calibration_number_token(resolved.flow_floor) << " max "
                            << calibration_number_token(resolved.flow_limit) << " cap " << cap << std::endl;
    }
    for (const CalibrationCause &warning : calibration_flow_warnings(resolved))
        print_calibration_cause("warning", warning);
}

// ---- the run of a calibration's export -------------------------------------------------------------------------

// The folder of the calibration tests' lists of runs, under the data directory the console runs with
static std::string calibration_runs_folder()
{
    return (boost::filesystem::path(data_dir()) / "calibration_runs").string();
}

// Now in UTC, as a run records its time: 2026-11-23T16:40:05Z
static std::string calibration_run_time()
{
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const auto day = std::chrono::floor<std::chrono::days>(now);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss<std::chrono::seconds> time{now - day};
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02u-%02uT%02d:%02d:%02dZ", int(date.year()), unsigned(date.month()),
                  unsigned(date.day()), int(time.hours().count()), int(time.minutes().count()),
                  int(time.seconds().count()));
    return text;
}

// No number taken, or no record added to the list: one line, the counter and its reason, then the counter lines.
// The export goes on, its run line as the file holds it.
static void print_run_not_recorded(const std::string &word)
{
    DBG_COUNT_LOAD("CAL_RUN_NOT_RECORDED");
    dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_NOT_RECORDED reason=%s", word.c_str());
    boost::nowide::cout << "calibration: run not recorded " << word << std::endl;
    print_calibration_counters();
}

// The text holds no run line, or its line does not take the number's digits: as a run not recorded, under the
// counter of a missed stamp
static void print_run_stamp_missed(const std::string &word)
{
    DBG_COUNT_LOAD("CAL_RUN_STAMP_MISSED");
    dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_STAMP_MISSED reason=%s", word.c_str());
    boost::nowide::cout << "calibration: run not recorded " << word << std::endl;
    print_calibration_counters();
}

// A run of a calibration's export: its number, written into the file, and its record, which is added to the list
// once the file has its final name
struct ConsoleCalibrationRun
{
    uint64_t number = 0;
    CalibrationRun record;
};

// Takes the run of a calibration's export and writes its number into the file the export wrote from text. A text
// with no run line takes no number. Nothing where no number was written: the file keeps ten zeros, its name gets no
// suffix and no run is recorded. A number taken and not written stays taken, as every number does.
static std::optional<ConsoleCalibrationRun> take_calibration_run(const Print &print, const Calibration &calibration,
                                                                 std::string_view text, const std::string &path)
{
    if (!calibration_run_field(text).has_value())
    {
        print_run_stamp_missed("line");
        return std::nullopt;
    }
    // Each object of a test has its own list, under the id of the test with that object
    std::string why;
    const std::optional<uint64_t> number = calibration_runs_take_number(calibration_runs_folder(),
                                                                        calibration_offering_id(calibration.recipe()),
                                                                        &why);
    if (!number.has_value())
    {
        print_run_not_recorded(why);
        return std::nullopt;
    }
    // The preset names the print's configuration holds; the filament is the one at the test's tool
    const DynamicPrintConfig &config = print.full_print_config();
    const auto name_of = [&config](const char *key)
    {
        const auto *opt = config.option<ConfigOptionString>(key);
        return opt != nullptr ? opt->value : std::string();
    };
    std::string filament;
    if (const auto *filaments = config.option<ConfigOptionStrings>("filament_settings_id");
        filaments != nullptr && !filaments->values.empty())
        filament = filaments->get_at(size_t(std::max(calibration.resolved().extruder, 0)));
    std::optional<CalibrationRun> record = calibration_run_record(print, *number, calibration_run_time(),
                                                                  boost::filesystem::path(path).filename().string(),
                                                                  name_of("printer_settings_id"), filament,
                                                                  name_of("print_settings_id"));
    if (!record.has_value())
    {
        // Not reached after an export: the print that exported holds an object of its test
        print_run_not_recorded("record");
        return std::nullopt;
    }
    if (!calibration_stamp_run_file(path, *number, &why))
    {
        if (why == "line" || why == "digits")
            print_run_stamp_missed(why);
        else
            print_run_not_recorded(why);
        return std::nullopt;
    }
    return ConsoleCalibrationRun{*number, std::move(*record)};
}

// A value of the checker's FAIL line as one word: a list's entries joined by commas, an empty list as []
static std::string checker_list(const std::vector<std::string> &words)
{
    if (words.empty())
        return "[]";
    std::string out = words.front();
    for (size_t i = 1; i < words.size(); ++i)
        out += ',' + words[i];
    return out;
}

// Numbers as tokens; a band start that no layer gives is absent
static std::string checker_numbers(const std::vector<double> &values)
{
    std::vector<std::string> words;
    for (const double value : values)
        words.push_back(std::isfinite(value) ? calibration_number_token(value) : std::string("-"));
    return checker_list(words);
}

// Shown texts and codes as tokens
static std::string checker_texts(const std::vector<std::string> &texts)
{
    std::vector<std::string> words;
    for (const std::string &text : texts)
        words.push_back(calibration_token(text));
    return checker_list(words);
}

static bool checker_numbers_equal(const std::vector<double> &a, const std::vector<double> &b, double tolerance)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (!(std::abs(a[i] - b[i]) <= tolerance))
            return false;
    return true;
}

// The band starts of a self-test on its fixture's layers: those of the test's first object in the applied print, its
// layers listed as the engine lists them before it slices
static std::vector<double> checker_band_starts(const Print &print, const Calibration &calibration)
{
    for (const PrintObject *object : print.objects())
        if (calibration.owns(object->model_object()->id()))
        {
            std::vector<coordf_t> profile;
            PrintObject::update_layer_height_profile(*object->model_object(), object->slicing_parameters(), profile);
            return calibration_band_starts(calibration.resolved(),
                                           generate_object_layers(object->slicing_parameters(), profile));
        }
    return {};
}

// One self-test of a calibration file, run as a console run of the test would be: the values its params give
// committed with its build where an entry of the file has it, one update on the fixture, one apply. A guard counter
// that rose during the update fails it first. The fields of expect it states are compared in the order of the format;
// the first that differs fails it with the field, what the run gave and what the recipe expects. A recipe or a field
// whose mechanism this build lacks skips it. Returns false on a FAIL.
static bool run_calibration_selftest(const std::string &file, const std::shared_ptr<const CalibrationRecipe> &recipe,
                                     const CalibrationSelfTest &test, const DynamicPrintConfig &fixture)
{
    const std::string check = file + " selftest \"" + test.name + "\"";
    CalibrationCommitted committed;
    for (const auto &[id, value] : test.params)
    {
        CalibrationParamValue param;
        param.id = id;
        param.value = value;
        param.edited = true;
        committed.params.push_back(std::move(param));
    }
    committed.variant = test.variant;
    // A build is committed where an entry of the file has it, as the console's --cal-build is
    const bool build_in_file = !test.build.empty() && std::any_of(recipe->in_force.begin(), recipe->in_force.end(),
                                                                  [&test](const CalibrationRecipeInForce &entry)
                                                                  { return entry.build == test.build; });
    if (build_in_file)
        committed.build = test.build;

    // A guard that rises during the update fails the self-test before anything else is weighed: both guards carry the
    // code of a SKIP, and a build that is wrong must not read as one that lacks a mechanism
    static const char *const guard_counters[] = {"CAL_RESOLVER_GUARD", "CAL_BUILDER_GUARD"};
    uint64_t guards_before[std::size(guard_counters)];
    for (size_t i = 0; i < std::size(guard_counters); ++i)
        guards_before[i] = calibration_counter(guard_counters[i]);
    Model model;
    update_calibration(model, recipe, committed, fixture);
    for (size_t i = 0; i < std::size(guard_counters); ++i)
        if (calibration_counter(guard_counters[i]) > guards_before[i])
        {
            boost::nowide::cout << "FAIL " << check << " guard " << guard_counters[i] << " -" << std::endl;
            return false;
        }
    const CalibrationPtr calibration = model.calibration();
    if (!calibration)
    {
        boost::nowide::cout << "FAIL " << check << " refused - "
                            << (test.refused.empty() ? std::string("-") : calibration_token(test.refused)) << std::endl;
        return false;
    }
    Print print;
    update_instances_outside_state(model, fixture);
    MultipleBedsUtils::with_single_bed_model_fff(model, 0,
                                                 [&print, &model, &fixture]() { print.apply(model, fixture); });
    const std::vector<CalibrationCause> causes = calibration_refusal_causes(print, *calibration);
    const CalibrationResolved &resolved = calibration->resolved();

    std::vector<std::string> codes;
    bool lacks_mechanism = false;
    for (const CalibrationCause &cause : causes)
    {
        codes.push_back(cause.code);
        if (cause.code == CalibrationCode::not_in_this_build)
            lacks_mechanism = true;
    }
    if (lacks_mechanism && test.refused != CalibrationCode::not_in_this_build)
    {
        boost::nowide::cout << "SKIP " << check << ' ' << CalibrationCode::not_in_this_build << std::endl;
        return true;
    }

    std::string field, got, expected;
    const auto differs = [&field, &got, &expected](const char *name, std::string run, std::string wanted)
    {
        if (!field.empty())
            return;
        field = name;
        got = std::move(run);
        expected = std::move(wanted);
    };
    const bool refused_as_expected = test.refused.empty() ? causes.empty()
                                                          : std::any_of(causes.begin(), causes.end(),
                                                                        [&test](const CalibrationCause &cause)
                                                                        { return cause.code == test.refused; });
    if (!refused_as_expected)
        differs("refused", checker_texts(codes),
                test.refused.empty() ? std::string("-") : calibration_token(test.refused));
    if (test.count && *test.count != int(resolved.bands.size()))
        differs("count", std::to_string(resolved.bands.size()), std::to_string(*test.count));
    if (test.values)
    {
        std::vector<double> values;
        for (const CalibrationBand &band : resolved.bands)
            values.push_back(band.value);
        // Two swept values are equal within 1e-9
        if (!checker_numbers_equal(values, *test.values, 1e-9))
            differs("values", checker_numbers(values), checker_numbers(*test.values));
    }
    if (test.shown)
    {
        std::vector<std::string> shown;
        for (const CalibrationBand &band : resolved.bands)
            shown.push_back(band.shown);
        if (shown != *test.shown)
            differs("shown", checker_texts(shown), checker_texts(*test.shown));
    }
    if (test.starts_mm)
    {
        const std::vector<double> starts = checker_band_starts(print, *calibration);
        // Two band starts are equal within 1e-9
        if (!checker_numbers_equal(starts, *test.starts_mm, 1e-9))
            differs("starts_mm", checker_numbers(starts), checker_numbers(*test.starts_mm));
    }
    if (!test.hidden.empty())
    {
        // Each id against the value in force the resolved test holds for it, equal within 1e-9, as id=value; an id it
        // does not hold reads "-", and a value in force that is a text reads as its text
        std::vector<std::string> run_values, wanted_values;
        bool equal = true;
        for (const auto &[id, wanted] : test.hidden)
        {
            const auto held = std::find_if(resolved.params.begin(), resolved.params.end(),
                                           [&id](const CalibrationParamValue &param) { return param.id == id; });
            std::string run = "-";
            if (held == resolved.params.end())
                equal = false;
            else if (!held->text.empty())
            {
                run = calibration_token(held->text);
                equal = false;
            }
            else
            {
                run = calibration_number_token(held->value);
                if (!(std::abs(held->value - wanted) <= 1e-9))
                    equal = false;
            }
            run_values.push_back(calibration_token(id) + '=' + run);
            wanted_values.push_back(calibration_token(id) + '=' + calibration_number_token(wanted));
        }
        if (!equal)
            differs("hidden", checker_list(run_values), checker_list(wanted_values));
    }
    if (test.fastest_flow && !(std::abs(resolved.fastest_flow - *test.fastest_flow) <= CAL_FLOW_TOLERANCE_MM3_S))
        differs("fastest_flow", calibration_number_token(resolved.fastest_flow),
                calibration_number_token(*test.fastest_flow));
    if (test.flow_limit && !(std::abs(resolved.flow_limit - *test.flow_limit) <= CAL_FLOW_TOLERANCE_MM3_S))
        differs("flow_limit", calibration_number_token(resolved.flow_limit),
                calibration_number_token(*test.flow_limit));
    if (test.warnings)
    {
        std::vector<std::string> warnings;
        for (const CalibrationCause &warning : calibration_flow_warnings(resolved))
            warnings.push_back(warning.code);
        if (warnings != *test.warnings)
            differs("warnings", checker_texts(warnings), checker_texts(*test.warnings));
    }
    if (!test.at_band.empty())
    {
        // Each band's number against what the run the print would record shows for it, as count=shown; a count the
        // run has no band of reads "-"
        const std::optional<CalibrationRun> run = calibration_run_record(print, 1, "", "", "", "", "");
        std::vector<std::string> run_reads, wanted_reads;
        bool equal = run.has_value();
        for (const auto &[count, wanted] : test.at_band)
        {
            std::optional<CalibrationCountRead> read;
            if (run)
                read = calibration_read_by_count(*recipe, *run, count);
            if (!read || read->shown != wanted)
                equal = false;
            run_reads.push_back(std::to_string(count) + '=' + (read ? calibration_token(read->shown) : "-"));
            wanted_reads.push_back(std::to_string(count) + '=' + calibration_token(wanted));
        }
        if (!equal)
            differs("at_band", checker_list(run_reads), checker_list(wanted_reads));
    }
    if (!field.empty())
    {
        boost::nowide::cout << "FAIL " << check << ' ' << field << ' ' << got << ' ' << expected << std::endl;
        return false;
    }
    // The fields read through the window, choices, the read-out by height and the derived read-out have no mechanism
    // yet. A build that no entry of the file has is not committed: a self-test that names one would pass on a value
    // nothing read.
    if (!test.options.empty() || !test.at_height.empty() || !test.read.empty() || test.fields ||
        (!test.build.empty() && !build_in_file))
    {
        boost::nowide::cout << "SKIP " << check << ' ' << CalibrationCode::not_in_this_build << std::endl;
        return true;
    }
    boost::nowide::cout << "PASS " << check << std::endl;
    return true;
}

// The words of a refusal on the checker's FAIL line: its code and its arguments, or "-" where the reader gave none
static std::string checker_cause(const std::optional<CalibrationCause> &refused)
{
    if (!refused)
        return "-";
    std::string words = refused->code;
    for (const std::string &arg : refused->args)
        words += ' ' + arg;
    return words;
}

// What the release's table offers, read from the table alone, before any file: one line for each row, which is one
// file of a test and the number of its object in the test's submenu,
//     offering <test id> <file> <number> <offering id>
// the file "-" for a row with none. The offering id is the one a run of that file carries.
static void print_calibration_offerings(const CalibrationSupported &supported)
{
    for (const CalibrationSupportedTest &test : supported)
    {
        CalibrationRecipe offered;
        offered.id = test.id;
        offered.object_number = test.object;
        boost::nowide::cout << "offering " << calibration_token(test.id) << ' '
                            << (test.file.empty() ? std::string("-") : calibration_token(test.file)) << ' '
                            << test.object << ' ' << calibration_token(calibration_offering_id(offered)) << std::endl;
    }
}

// --check-calibration <file or folder> [--fixtures <folder>]: first one line for each row of the release's table, then
// one line for each file the calibration reader loads or refuses, and with --fixtures one for each self-test, run on
// the fixture it names; then the counters of the run and the verdict, which the gate reads instead of the exit status.
// A folder's *.3mf files are checked in the order of their names.
static bool check_calibration_files(const Data &cli, const std::string &target)
{
    namespace fs = boost::filesystem;
    const CalibrationSupported &supported = calibration_supported_tests();
    print_calibration_offerings(supported);

    std::vector<fs::path> files;
    boost::system::error_code ec;
    if (fs::is_directory(target, ec))
    {
        for (fs::directory_iterator it(target, ec), end; !ec && it != end; it.increment(ec))
        {
            boost::system::error_code file_ec;
            if (fs::is_regular_file(it->path(), file_ec) && boost::iequals(it->path().extension().string(), ".3mf"))
                files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
    }
    else
        files.emplace_back(target);

    const std::string fixtures = cli.input_config.has("fixtures") ? cli.input_config.opt_string("fixtures")
                                                                  : std::string();
    // Each fixture is loaded once
    struct Fixture
    {
        bool missing = false;
        std::shared_ptr<const DynamicPrintConfig> config; // null when it is missing or could not be loaded
    };
    std::map<std::string, Fixture> fixture_configs;
    bool failed = false;
    for (const fs::path &path : files)
    {
        const std::string file = calibration_token(path.filename().string());
        const CalibrationFileResult loaded = load_calibration_file(path.string(), supported);
        if (!loaded.file || !loaded.file->recipe)
        {
            boost::nowide::cout << "FAIL " << file << " load " << checker_cause(loaded.refused) << std::endl;
            failed = true;
            continue;
        }
        boost::nowide::cout << "PASS " << file << " load" << std::endl;
        if (fixtures.empty())
            continue;
        for (const CalibrationSelfTest &test : loaded.file->recipe->selftest)
        {
            const auto [entry, fresh] = fixture_configs.try_emplace(test.fixture);
            Fixture &fixture = entry->second;
            if (fresh)
            {
                const fs::path fixture_path = fs::path(fixtures) / (test.fixture + ".ini");
                boost::system::error_code exists_ec;
                if (!fs::exists(fixture_path, exists_ec))
                    fixture.missing = true;
                else if (auto config = std::make_shared<DynamicPrintConfig>();
                         load_calibration_fixture(fixture_path.string(), cli, *config))
                    fixture.config = std::move(config);
            }
            // A self-test whose fixture is missing, or cannot be loaded, fails
            if (!fixture.config)
            {
                if (fixture.missing)
                    print_calibration_refusal(CalibrationCause{CalibrationCode::fixture_missing, {test.fixture}});
                boost::nowide::cout << "FAIL " << file << " selftest \"" << test.name << "\" fixture - "
                                    << calibration_token(test.fixture) << std::endl;
                failed = true;
                continue;
            }
            if (!run_calibration_selftest(file, loaded.file->recipe, test, *fixture.config))
                failed = true;
        }
    }
    // Nothing is sliced, so the counters are lines of their own, before the verdict, which stays the last line
    print_calibration_counters();
    boost::nowide::cout << (failed ? "check_calibration: FAIL" : "check_calibration: PASS") << std::endl;
    return !failed;
}

#if defined(PREFLIGHT_TEST_HOOKS)
// --import-orca-bundle <file> --datadir <folder>, a test hook: loads the folder's profiles as a start loads them (an
// empty folder gives the defaults), runs the OrcaSlicer bundle import on them as the application does, keeping both
// profiles whenever a name is already the user's, and prints what the import did as one JSON object on stdout. The
// importer writes the profiles into the folder. Without --datadir nothing is run, so the user's own data folder is
// never written. False, with one line on stderr, when the bundle is missing or the folder cannot be loaded.
static bool import_orca_bundle(const Data &cli, const std::string &bundle_path)
{
    boost::system::error_code ec;
    if (!boost::filesystem::is_regular_file(bundle_path, ec))
    {
        boost::nowide::cerr << "import-orca-bundle: the bundle file \"" << bundle_path << "\" does not exist."
                            << std::endl;
        return false;
    }
    if (!cli.misc_config.has("datadir"))
    {
        boost::nowide::cerr << "import-orca-bundle: no data folder was given with --datadir." << std::endl;
        return false;
    }

    // A missing preFlight.ini leaves the defaults; the substitutions a load lists are not the import's
    AppConfig app_config(AppConfig::EAppMode::Editor);
    std::string load_error;
    if (app_config.exists())
        load_error = app_config.load();
    PresetBundle preset_bundle;
    if (load_error.empty())
    {
        try
        {
            preset_bundle.setup_directories();
            preset_bundle.set_default_suppressed(app_config.get_bool("no_defaults"));
            preset_bundle.load_presets(app_config, ForwardCompatibilitySubstitutionRule::EnableSystemSilent);
        }
        catch (const std::exception &ex)
        {
            load_error = ex.what();
            if (load_error.empty())
                load_error = "unknown error";
        }
    }
    if (!load_error.empty())
    {
        for (char &c : load_error)
            if (c == '\n' || c == '\r')
                c = ' ';
        boost::nowide::cerr << "import-orca-bundle: the data folder \"" << data_dir()
                            << "\" could not be loaded: " << load_error << std::endl;
        return false;
    }

    // Every name the import asks about is answered Keep Both, and listed
    std::vector<std::string> clashes;
    ProfileIntake intake("Untitled",
                         [&clashes](const std::string &existing_name)
                         {
                             clashes.push_back(existing_name);
                             ProfileClashAnswer answer;
                             answer.choice = ProfileClashChoice::KeepBoth;
                             return answer;
                         });

    // The counters after the folder's load, so that only what the import counted is listed
    std::map<std::string, uint64_t> counters_before;
    for (const auto &[name, value] : DbgCounters::inst().values())
        counters_before[name] = value;

    // The stores move the presets each extruder's filament points to, so the names are kept over the import, as the
    // application keeps them. The default options import all three types.
    preset_bundle.cache_extruder_filaments_names();
    OrcaConfigImporter importer;
    OrcaConfigImporter::ImportResult result;
    try
    {
        result = importer.import_bundle(bundle_path, preset_bundle, OrcaConfigImporter::ImportOptions(), intake);
    }
    catch (const std::exception &ex)
    {
        result.errors.push_back(std::string("Import failed: ") + ex.what());
    }
    preset_bundle.reset_extruder_filaments();

    using Json = nlohmann::ordered_json;
    auto profiles = [](const std::vector<OrcaConfigImporter::ImportedProfile> &list)
    {
        Json array = Json::array();
        for (const OrcaConfigImporter::ImportedProfile &profile : list)
        {
            Json entry;
            entry["name"] = profile.name;
            entry["renamed_from"] = profile.renamed_from;
            array.push_back(std::move(entry));
        }
        return array;
    };
    auto type_name = [](Preset::Type type) -> const char *
    {
        switch (type)
        {
        case Preset::TYPE_PRINTER:
            return "printer";
        case Preset::TYPE_FILAMENT:
            return "filament";
        case Preset::TYPE_PRINT:
            return "print";
        default:
            return "other";
        }
    };

    Json out;
    out["bundle"] = bundle_path;
    out["success"] = result.success;
    Json imported;
    imported["printer"] = profiles(result.imported_printers);
    imported["filament"] = profiles(result.imported_filaments);
    imported["print"] = profiles(result.imported_prints);
    out["imported"] = std::move(imported);
    out["errors"] = result.errors;
    Json not_saved = Json::array();
    for (const OrcaConfigImporter::ProfileNotSaved &profile : result.not_saved)
    {
        Json entry;
        entry["name"] = profile.name;
        entry["file"] = profile.file;
        entry["error"] = profile.error.value();
        entry["error_message"] = system_error_sentence(profile.error);
        not_saved.push_back(std::move(entry));
    }
    out["not_saved"] = std::move(not_saved);
    out["dropped_keys"] = result.dropped_keys;
    Json parents_not_found = Json::array();
    for (const OrcaConfigImporter::ParentNotFound &profile : result.parents_not_found)
    {
        Json entry;
        entry["name"] = profile.name;
        entry["parent"] = profile.parent;
        entry["type"] = type_name(profile.type);
        parents_not_found.push_back(std::move(entry));
    }
    out["parents_not_found"] = std::move(parents_not_found);
    // Filaments imported with the build plate not heated, by the names they are stored under
    out["bed_not_heated"] = result.bed_not_heated;
    out["lossy_mappings"] = result.lossy_mappings;
    out["gcode_warnings"] = result.gcode_warnings;
    // One entry for each value of each profile
    Json substitutions = Json::array();
    for (const PresetConfigSubstitutions &profile : result.substitutions)
        for (const ConfigSubstitution &substitution : profile.substitutions)
        {
            Json entry;
            entry["profile"] = profile.preset_name;
            entry["type"] = type_name(profile.preset_type);
            entry["key"] = substitution.opt_def != nullptr ? substitution.opt_def->opt_key : std::string();
            entry["before"] = substitution.old_value;
            entry["after"] = substitution.new_value ? substitution.new_value->serialize() : std::string();
            substitutions.push_back(std::move(entry));
        }
    out["substitutions"] = std::move(substitutions);
    out["clashes"] = clashes;
    // Each counter the import raised and by how much, by name
    std::map<std::string, uint64_t> raised;
    for (const auto &[name, value] : DbgCounters::inst().values())
    {
        const auto it = counters_before.find(name);
        const uint64_t before = it == counters_before.end() ? 0 : it->second;
        if (value > before)
            raised[name] = value - before;
    }
    Json counters = Json::object();
    for (const auto &[name, value] : raised)
        counters[name] = value;
    out["counters"] = std::move(counters);

    // ASCII only, with any byte that is not UTF-8 replaced, so the line reads the same through any console code page
    boost::nowide::cout << out.dump(-1, ' ', true, Json::error_handler_t::replace) << std::endl;
    return true;
}
#endif

bool process_actions(Data &cli, const DynamicPrintConfig &print_config, std::vector<Model> &models)
{
    DynamicPrintConfig &actions = cli.actions_config;
    DynamicPrintConfig &transform = cli.transform_config;

    // A calibration run prints its test before any action's output. A refused test stops every action and nothing is
    // written. The print made from the test gives the causes: the test's own and any its check adds. A test that lies
    // off the bed is left out of that print, which then gives none, so the test's own causes are printed. Each cause's
    // sentence is the one the application's notice gives it.
    const CalibrationPtr calibration = cli.input_config.has("calibration") && !models.empty()
                                           ? models.front().calibration()
                                           : CalibrationPtr();
    if (calibration)
    {
        print_calibration_test(*calibration);
        if (!calibration->causes().empty())
        {
            Model &model = models.front();
            Print refused_print;
            update_instances_outside_state(model, print_config);
            MultipleBedsUtils::with_single_bed_model_fff(model, 0, [&refused_print, &model, &print_config]()
                                                         { refused_print.apply(model, print_config); });
            const std::vector<CalibrationCause> causes = calibration_refusal_causes(refused_print, *calibration);
            for (const CalibrationCause &cause : causes)
                print_calibration_cause("refused", cause);
            // A cause that a guard of the resolver or of the builder raised reads as an internal error, as it does in
            // the application. The console builds the test once, so a guard counter above 0 rose in that build.
            const bool guard_rose = calibration_counter("CAL_RESOLVER_GUARD") > 0 ||
                                    calibration_counter("CAL_BUILDER_GUARD") > 0;
            // A foreign object is named by its own name, as it is in the application
            std::vector<CalibrationCheckObject> objects;
            for (const ModelObject *object : model.objects)
            {
                const size_t printable = size_t(std::count_if(object->instances.begin(), object->instances.end(),
                                                              [](const ModelInstance *instance)
                                                              { return instance->printable; }));
                objects.push_back({object->id(), object->name, printable, 0});
            }
            // The sentences are made before the counters are printed: a cause with no sentence, or one short of an
            // argument, is counted while its sentence is made. Nothing is sliced, so no counter block is written: the
            // counters are lines of their own. The console has no interface language, so the recipe's own English is
            // used.
            std::string message;
            for (const CalibrationNoticeLine &line :
                 calibration_notice_lines(*calibration, causes, objects, std::string(), guard_rose))
            {
                if (!message.empty())
                    message += '\n';
                message += line.text;
            }
            print_calibration_counters();
            boost::nowide::cerr << message << std::endl;
            return false;
        }
        // A build or a value the command line set and the test in force does not use refuses the run in the same way,
        // after the test's own causes and before any action. It names no object and raises no guard.
        const std::vector<CalibrationCause> unused = calibration_unused_causes(*calibration, print_config);
        if (!unused.empty())
        {
            for (const CalibrationCause &cause : unused)
                print_calibration_cause("refused", cause);
            std::string message;
            for (const CalibrationNoticeLine &line :
                 calibration_notice_lines(*calibration, unused, {}, std::string(), false))
            {
                if (!message.empty())
                    message += '\n';
                message += line.text;
            }
            print_calibration_counters();
            boost::nowide::cerr << message << std::endl;
            return false;
        }
    }

    // doesn't need any aditional input

    if (actions.has("help"))
    {
        print_help();
    }
    if (actions.has("help_fff"))
    {
        print_help(true, ptFFF);
    }

    if (actions.has("dump_config_defs"))
    {
        dump_config_defs();
    }

    if (actions.has("check_settings_spec"))
    {
        const int failures = check_settings_spec(boost::nowide::cerr);
        boost::nowide::cout << "settings spec: " << failures << " failure(s)" << std::endl;
        if (failures > 0)
            return false;
    }

    // Calibration files, checked by the reader the application uses, and their self-tests on the fixtures
    if (actions.has("check_calibration"))
    {
        if (!check_calibration_files(cli, actions.opt_string("check_calibration")))
            return false;
    }

#if defined(PREFLIGHT_TEST_HOOKS)
    // The OrcaSlicer bundle import without the window, for the harness
    if (actions.has("import_orca_bundle"))
    {
        if (!import_orca_bundle(cli, actions.opt_string("import_orca_bundle")))
            return false;
    }
#endif

    if (actions.has("info"))
    {
        if (models.empty())
        {
            boost::nowide::cerr << "error: cannot show info for empty models." << std::endl;
            return false;
        }
        // --info works on unrepaired model
        for (Model &model : models)
        {
            model.add_default_instances();
            model.print_info();
        }
    }

    if (actions.has("save"))
    {
        // A calibration file is never overwritten
        if (is_calibration_3mf(actions.opt_string("save")))
        {
            print_calibration_refusal(
                CalibrationCause{CalibrationCode::target_is_calibration_file, {actions.opt_string("save")}});
            return false;
        }
        print_config.save(actions.opt_string("save"));
    }

    if (models.empty() && (actions.has("export_stl") || actions.has("export_obj") || actions.has("export_3mf")))
    {
        boost::nowide::cerr << "error: cannot export empty models." << std::endl;
        return false;
    }

    const std::string output = cli.misc_config.has("output") ? cli.misc_config.opt_string("output") : "";

    if (actions.has("export_stl"))
    {
        for (auto &model : models)
            model.add_default_instances();
        if (!export_models(models, IO::STL, output))
            return false;
    }
    if (actions.has("export_obj"))
    {
        for (auto &model : models)
            model.add_default_instances();
        if (!export_models(models, IO::OBJ, output))
            return false;
    }
    if (actions.has("export_3mf"))
    {
        if (!export_models(models, IO::TMF, output))
            return false;
    }

    if (actions.has("slice") || actions.has("export_gcode"))
    {
        const Vec2crd gap{s_multiple_beds.get_bed_gap()};
        arr2::ArrangeBed bed = arr2::to_arrange_bed(get_bed_shape(print_config), gap);
        arr2::ArrangeSettings arrange_cfg;
        arrange_cfg.set_distance_from_objects(min_object_distance(print_config));

        for (Model &model : models)
        {
            // If all objects have defined instances, their relative positions will be
            // honored when printing (they will be only centered, unless --dont-arrange
            // is supplied); if any object has no instances, it will get a default one
            // and all instances will be rearranged (unless --dont-arrange is supplied).
            // A calibration's body stands where the builder put it.
            if (!model.calibration() && (!transform.has("dont_arrange") || !transform.opt_bool("dont_arrange")))
            {
                if (transform.has("center"))
                {
                    Vec2d c = transform.option<ConfigOptionPoint>("center")->value;
                    arrange_objects(model, arr2::InfiniteBed{scaled(c)}, arrange_cfg);
                }
                else
                    arrange_objects(model, bed, arrange_cfg);
            }

            Print fff_print;
            PrintBase *print = static_cast<PrintBase *>(&fff_print);
            for (auto *mo : model.objects)
                fff_print.auto_assign_extruders(mo);

#ifdef PREFLIGHT_PYTHON_PREPROCESSOR
            // Preprocessing scripts run in the console only on explicit request. --allow-scripts grants the
            // consent the GUI collects through its dialog, uses the default category order and resolves
            // relative script paths against the first input file's directory. Without it, scripts enabled in
            // the loaded profiles are skipped with a visible warning rather than silently.
            bool scripts_configured = false;
            for (const char *enabled_key :
                 {"preprocessing_enabled_print", "preprocessing_enabled_filament", "preprocessing_enabled_printer"})
            {
                const auto *opt = print_config.opt<ConfigOptionBool>(enabled_key);
                if (opt != nullptr && opt->value)
                    scripts_configured = true;
            }
            const bool allow_scripts = cli.misc_config.has("allow-scripts") &&
                                       cli.misc_config.opt_bool("allow-scripts");
            if (allow_scripts)
            {
                fff_print.set_preprocessing_consent(true);
                fff_print.set_preprocessing_category_order("print,filament,printer");
                if (cli.misc_config.has("script-timeout"))
                    fff_print.set_preprocessing_timeout_seconds(
                        std::max(0.0, cli.misc_config.opt_float("script-timeout")) * 60.0);
                if (!model.objects.empty() && !model.objects.front()->input_file.empty())
                    fff_print.set_project_dir(
                        boost::filesystem::path(model.objects.front()->input_file).parent_path().string());
                boost::nowide::cout << "[PP] preprocessing scripts enabled by --allow-scripts"
                                    << (scripts_configured ? "" : " (none enabled in the loaded profiles)")
                                    << std::endl;
            }
            else if (scripts_configured)
            {
                boost::nowide::cerr << "Warning: preprocessing scripts are enabled in the loaded profiles but "
                                       "skipped; pass --allow-scripts to run them."
                                    << std::endl;
            }
#endif

            update_instances_outside_state(model, print_config);
            const bool reslice_requested = cli.misc_config.has("reslice") &&
                                           !cli.misc_config.opt_string("reslice").empty();
            std::map<std::string, uint64_t> model_before;
            if (reslice_requested)
                model_fingerprint(model, model_before);
            MultipleBedsUtils::with_single_bed_model_fff(model, 0, [&print, &model, &print_config]()
                                                         { print->apply(model, print_config); });

            std::vector<std::string> warnings;
            std::string err = print->validate(&warnings);
            if (!err.empty())
            {
                // A calibration's causes are printed as tokens before the message that names them, then its
                // counters, since nothing is sliced and no counter block is written
                if (model.calibration())
                {
                    for (const CalibrationCause &cause : fff_print.calibration_causes())
                        print_calibration_cause("refused", cause);
                    print_calibration_counters();
                }
                boost::nowide::cerr << err << std::endl;
                return false;
            }
            // An abrasive filament on a nozzle not marked hardened, a nozzle the print profile is not tuned for and
            // a filament hotter than its extruder's maximum warn once per extruder, a seam gap wider than the nozzle
            // once per seam gap, and the export proceeds; the other warning tokens are notices of the GUI and are not
            // printed here
            {
                const DynamicPrintConfig &full_config = print->full_print_config();
                const auto *filament_ids = full_config.option<ConfigOptionStrings>("filament_settings_id");
                const auto int_at = [&full_config](const char *key, unsigned int extruder)
                {
                    const auto *opt = full_config.option<ConfigOptionInts>(key);
                    return opt != nullptr && !opt->values.empty() ? opt->get_at(extruder) : 0;
                };
                const auto *nozzle_diameters = full_config.option<ConfigOptionFloats>("nozzle_diameter");
                // The console never normalizes a print preset, so the pin is read as stored and a record it
                // skips is counted here
                const TunedNozzles tuned = read_tuned_nozzles(full_config);
                for (size_t i = 0; i < tuned.rejected; ++i)
                    DBG_COUNT_LOAD("TUNED_NOZZLE_RECORD_REJECTED");
                const std::string tuned_text = nozzles_text(tuned.nozzles);
                for (const std::string &warning : warnings)
                {
                    for (const unsigned int extruder : warning_extruders(warning, "_ABRASIVE_FILAMENT_PLAIN_NOZZLE:"))
                    {
                        const std::string filament = filament_ids != nullptr && !filament_ids->values.empty()
                                                         ? filament_ids->get_at(extruder)
                                                         : std::string();
                        boost::nowide::cerr << "Warning: extruder " << extruder + 1 << ": "
                                            << (filament.empty() ? std::string("the filament") : "filament " + filament)
                                            << " is abrasive and its nozzle is not marked hardened." << std::endl;
                        DBG_COUNT_LOAD("ABRASIVE_FILAMENT_PLAIN_NOZZLE");
                    }
                    for (const unsigned int extruder : warning_extruders(warning, "_NOZZLE_TEMPERATURE_ABOVE_MAX:"))
                    {
                        const std::string filament = filament_ids != nullptr && !filament_ids->values.empty()
                                                         ? filament_ids->get_at(extruder)
                                                         : std::string();
                        // The higher of the filament's two temperatures, the one above the maximum
                        const int hottest = std::max(int_at("first_layer_temperature", extruder),
                                                     int_at("temperature", extruder));
                        boost::nowide::cerr << "Warning: extruder " << extruder + 1 << ": the nozzle temperature of "
                                            << (filament.empty() ? std::string("the filament") : filament) << " ("
                                            << hottest << " °C) is above the maximum of "
                                            << int_at("nozzle_temperature_max", extruder) << " °C." << std::endl;
                        DBG_COUNT_LOAD("NOZZLE_TEMPERATURE_ABOVE_MAX");
                    }
                    for (const unsigned int extruder : warning_extruders(warning, "_TUNED_NOZZLE_MISMATCH:"))
                    {
                        const std::string installed = nozzle_diameters != nullptr && !nozzle_diameters->values.empty()
                                                          ? nozzle_text(
                                                                installed_nozzle_identity(full_config, extruder))
                                                          : std::string();
                        boost::nowide::cerr << "Warning: extruder " << extruder + 1 << ": the installed nozzle ("
                                            << installed << ") is not one the print profile is tuned for ("
                                            << tuned_text << ")." << std::endl;
                        DBG_COUNT_LOAD("TUNED_NOZZLE_MISMATCH");
                    }
                    for (const SeamGapWide &wide : read_seam_gap_wide(warning))
                    {
                        boost::nowide::cerr << "Warning: extruder " << wide.extruder + 1 << ": "
                                            << seam_gap_wide_text(wide) << std::endl;
                        DBG_COUNT_LOAD("SEAM_GAP_WIDE");
                    }
                }
            }

            std::string outfile = output;

            if (print->empty())
                boost::nowide::cout << "Nothing to print for " << outfile
                                    << " . Either the print is empty or no object is fully inside the print volume."
                                    << std::endl;
            else
                try
                {
                    std::string outfile_final;
                    // --debug-geom: the sidecar sits next to the output path as given (before
                    // placeholder expansion); its path is printed once so a caller can find it.
                    if (Luminary::g_debug_geom)
                    {
                        const std::string sidecar = outfile + ".geom.wkt";
                        if (Luminary::dbg_geom_open(sidecar))
                            boost::nowide::cout << "Geometry sidecar: " << sidecar << std::endl;
                        else
                            boost::nowide::cerr << "Cannot open geometry sidecar " << sidecar << std::endl;
                    }
                    const auto t_process = std::chrono::steady_clock::now();
                    print->process();
                    const auto t_export = std::chrono::steady_clock::now();
                    // Pipeline geometry is in object space; the instance shifts let a reader
                    // place the records in print coordinates: one I|object|instance|dx|dy|name
                    // record each. The name is archive text: record separators are replaced.
                    if (Luminary::g_geom_file != nullptr)
                    {
                        size_t object_idx = 0;
                        for (const PrintObject *po : fff_print.objects())
                        {
                            std::string name = po->model_object()->name;
                            for (char &c : name)
                                if (c == '|' || c == '\n' || c == '\r')
                                    c = '_';
                            size_t instance_idx = 0;
                            for (const PrintInstance &pi : po->instances())
                                std::fprintf(Luminary::g_geom_file, "I|%zu|%zu|%.4f|%.4f|%s\n", object_idx,
                                             instance_idx++, unscaled<double>(pi.shift.x()),
                                             unscaled<double>(pi.shift.y()), name.c_str());
                            ++object_idx;
                        }
                    }
                    GCodeProcessorResult gcode_result;
                    // The outfile is processed by a PlaceholderParser.
                    const std::string input_file = fff_print.model().objects.empty()
                                                       ? ""
                                                       : fff_print.model().objects.front()->input_file;
                    // A calibration file is never overwritten. The export removes its target first, so the path is
                    // resolved here, tested before the export starts, and given to the export as resolved: a name
                    // made from the format in a folder may hold the time, and a second resolution could differ. The
                    // export resolves a path at which a folder stands into that folder, so the name is resolved
                    // until no folder stands at it; each round is one level deeper in folders that exist.
                    // A name made from the format, in a folder given or found, gets a calibration run's number;
                    // a file the user named keeps its name.
                    bool named_by_format = false;
                    if (!outfile.empty())
                    {
                        std::string target = fff_print.output_filepath(outfile);
                        boost::system::error_code folder_ec;
                        while (boost::filesystem::is_directory(target, folder_ec))
                            target = fff_print.output_filepath(target);
                        if (is_calibration_3mf(target))
                        {
                            print_calibration_refusal(
                                CalibrationCause{CalibrationCode::target_is_calibration_file, {target}});
                            Luminary::dbg_geom_close();
                            return false;
                        }
                        named_by_format = target != outfile;
                        outfile = target;
                    }
                    outfile = fff_print.export_gcode(outfile, &gcode_result, get_thumbnail_generator_cli(input_file));
                    // What the realised-value check warned of stops nothing: the file stands as written
                    if (const std::optional<CalibrationCause> &warning = fff_print.calibration_realised_warning();
                        warning.has_value())
                        print_calibration_cause("warning", *warning);
                    outfile_final = fff_print.print_statistics().finalize_output_path(outfile);
                    // A calibration's export that wrote a file takes its run here, before the export script, the
                    // post-processing scripts and the binary conversion; a refused export threw before this line
                    // and took none
                    std::optional<ConsoleCalibrationRun> calibration_run;
                    if (const CalibrationPtr &carried = fff_print.model().calibration();
                        carried != nullptr && !outfile.empty())
                    {
                        const std::string_view text = gcode_result.gcode_object != nullptr
                                                          ? std::string_view(gcode_result.gcode_object->text_buffer())
                                                          : std::string_view();
                        calibration_run = take_calibration_run(fff_print, *carried, text, outfile);
                        if (calibration_run.has_value() && named_by_format)
                            outfile_final = calibration_run_file_name(outfile_final, calibration_run->number);
                    }
                    if (outfile != outfile_final)
                    {
                        // The rename replaces a file at the final name, so that name is tested too; refused, the file
                        // written under the first name is removed
                        if (is_calibration_3mf(outfile_final))
                        {
                            boost::system::error_code remove_ec;
                            boost::filesystem::remove(outfile, remove_ec);
                            print_calibration_refusal(
                                CalibrationCause{CalibrationCode::target_is_calibration_file, {outfile_final}});
                            Luminary::dbg_geom_close();
                            return false;
                        }
                        if (Luminary::rename_file(outfile, outfile_final))
                        {
                            boost::nowide::cerr << "Renaming file " << outfile << " to " << outfile_final << " failed"
                                                << std::endl;
                            Luminary::dbg_geom_close();
                            return false;
                        }
                        outfile = outfile_final;
                    }
                    // The run is recorded under the name the file has now
                    if (calibration_run.has_value())
                    {
                        calibration_run->record.file_name = boost::filesystem::path(outfile).filename().string();
                        std::string why;
                        if (!calibration_runs_append(calibration_runs_folder(), calibration_run->record, &why))
                            print_run_not_recorded(why);
                    }
                    // The sidecar was opened under the -o name before slicing; follow the gcode to
                    // its placeholder-expanded name so `<gcode>.geom.wkt` holds.
                    if (Luminary::g_geom_file != nullptr && output + ".geom.wkt" != outfile + ".geom.wkt")
                    {
                        Luminary::dbg_geom_close();
                        if (Luminary::rename_file(output + ".geom.wkt", outfile + ".geom.wkt"))
                            boost::nowide::cerr << "Renaming geometry sidecar to " << outfile + ".geom.wkt"
                                                << " failed; it stays at " << output + ".geom.wkt" << std::endl;
                        else
                            boost::nowide::cout << "Geometry sidecar: " << outfile + ".geom.wkt" << std::endl;
                    }
#ifdef PREFLIGHT_PYTHON_PREPROCESSOR
                    // --export-to-script: the export script receives the text as written, before the
                    // post-processing scripts and the binary conversion, as it does in the application.
                    // It needs the consent --allow-scripts gives, and a script that fails fails the run.
                    if (cli.misc_config.has("export-to-script") && cli.misc_config.opt_bool("export-to-script"))
                    {
                        if (!allow_scripts)
                        {
                            boost::nowide::cerr << "--export-to-script needs --allow-scripts." << std::endl;
                            Luminary::dbg_geom_close();
                            return false;
                        }
                        if (!export_to_script(outfile, print_config, fff_print.preprocessing_timeout_seconds()))
                        {
                            Luminary::dbg_geom_close();
                            return false;
                        }
                    }
#endif
                    // Run the post-processing scripts on the text gcode file.
                    run_post_process_scripts(outfile, fff_print.full_print_config());

                    // Binarize after scripts have had their chance to modify the text
                    if (gcode_result.is_binary_file && gcode_result.binary_data.has_value())
                    {
                        std::string text_path = outfile + ".tmp";
                        boost::filesystem::rename(outfile, text_path);
                        GCodeProcessor::write_binary_gcode_from_file(outfile, text_path, *gcode_result.binary_data);
                        boost::filesystem::remove(text_path);
                    }

                    boost::nowide::cout << "Slicing result exported to " << outfile << std::endl;
                    if (reslice_requested)
                    {
                        std::map<std::string, uint64_t> model_after;
                        model_fingerprint(model, model_after);
                        report_model_changes(model_before, model_after);
                        // The first slice's phase times, so one run yields both the full-slice
                        // and the re-slice cost of the same delta.
                        const auto t_done = std::chrono::steady_clock::now();
                        boost::nowide::cout
                            << "[RESLICE] first process_ms="
                            << std::chrono::duration<double, std::milli>(t_export - t_process).count()
                            << " export_ms=" << std::chrono::duration<double, std::milli>(t_done - t_export).count()
                            << std::endl;
                        if (!reslice_with_delta(cli.misc_config.opt_string("reslice"), print_config, model, fff_print,
                                                outfile))
                        {
                            Luminary::dbg_geom_close();
                            return false;
                        }
                    }
                    Luminary::dbg_geom_close();
                    // Final totals including anything the gcode export stage counted after the
                    // block Print::process() printed; a parser keeps the last value per name.
                    if (Luminary::g_debug_mask != 0)
                        Luminary::DbgCounters::inst().dump("EXPORT");
                }
                catch (const std::exception &ex)
                {
                    // An exception of a type preFlight does not throw itself also leaves a guard report in the
                    // crash folder; preFlight's own errors and a cancel are expected
                    try
                    {
                        throw;
                    }
                    catch (const Luminary::Exception &)
                    {
                    }
                    catch (const Luminary::CanceledException &)
                    {
                    }
                    catch (const std::exception &e)
                    {
                        Luminary::crash::report_cpp_exception_guarded(typeid(e).name(), e.what());
                    }
                    Luminary::dbg_geom_close();
                    // A calibration's export refused by the realised-value check: its cause is printed as every
                    // calibration refusal is, and the export's counter block, which the refusal skipped, is written
                    if (const auto *refused = dynamic_cast<const CalibrationRefused *>(&ex))
                    {
                        print_calibration_cause("refused", refused->cause());
                        if (Luminary::g_debug_mask != 0)
                            Luminary::DbgCounters::inst().dump("EXPORT");
                    }
                    boost::nowide::cerr << ex.what() << std::endl;
                    return false;
                }
        }
    }

    return true;
}

} // namespace Luminary::CLI