///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <locale>
#include <sstream>
#include <string>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

#include <boost/filesystem.hpp>
#include <boost/nowide/args.hpp>
#include <boost/nowide/iostream.hpp>

#include "luminary/core/Prelude.hpp"
// The calibration reader, the one sequence that builds a test's plate, and the codes of their refusals
#include "luminary/calibration/CalibrationCodes.hpp"
#include "luminary/core/Semver.hpp"
#include "luminary/format/threemf/3mf.hpp"
#include "luminary/config/model/Config.hpp"
#include "luminary/config/bed_types/BedTypes.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/config/filament_overrides/HighFlowOverrides.hpp"
#include "luminary/config/nozzles/Nozzles.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/gcode/postprocess/PostProcessor.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/format/reader/FileReader.hpp"
#include "luminary/presets/preset/Preset.hpp"

#include "CLI/CLI.hpp"
#include "CLI/ProfilesSharingUtils.hpp"

namespace Luminary::CLI
{

PrinterTechnology get_printer_technology(const DynamicConfig &config)
{
    const ConfigOptionEnum<PrinterTechnology> *opt = config.option<ConfigOptionEnum<PrinterTechnology>>(
        "printer_technology");
    return (opt == nullptr) ? ptUnknown : opt->value;
}

// preFlight prints FFF only, so a source naming another technology is not a load error. The value
// travels to finalize_print_config, which counts it and reads it as FFF; the last source that names
// a technology wins, so a value the build does not print always reaches the counter.
static void adopt_printer_technology(PrinterTechnology &printer_technology, const DynamicConfig &config)
{
    const PrinterTechnology other_printer_technology = get_printer_technology(config);
    if (other_printer_technology != ptUnknown)
        printer_technology = other_printer_technology;
}

static void print_config_substitutions(const ConfigSubstitutions &config_substitutions, const std::string &file)
{
    if (config_substitutions.empty())
        return;
    boost::nowide::cout << "The following configuration values were substituted when loading \"" << file << "\":\n";
    for (const ConfigSubstitution &subst : config_substitutions)
        boost::nowide::cout << "\tkey = \"" << subst.opt_def->opt_key << "\"\t loaded = \"" << subst.old_value
                            << "\"\tsubstituted = \"" << subst.new_value->serialize() << "\"\n";
}

namespace
{
// A --load file read without the whole-config upgrades, so its keys are the ones the file holds. The upgrades run
// once the configuration it is laid over is known (apply_load_files).
class LoadFileAsRead : public DynamicPrintConfig
{
public:
    void handle_legacy_composite() override {}
};

struct LoadFile
{
    std::string path;
    // Held by pointer: the legacy nozzle pin a read holds for the upgrades is never copied or moved with a config
    std::unique_ptr<LoadFileAsRead> config;
};
} // namespace

static bool load_print_config(DynamicPrintConfig &print_config, PrinterTechnology &printer_technology, const Data &cli,
                              std::vector<LoadFile> &load_files)
{
    // first of all read the "--load" files if any; they are laid over the profiles or the project afterwards

    if (cli.input_config.has("load"))
    {
        const std::vector<std::string> &load_configs = cli.input_config.option<ConfigOptionStrings>("load")->values;
        ForwardCompatibilitySubstitutionRule config_substitution_rule =
            cli.misc_config.option<ConfigOptionEnum<ForwardCompatibilitySubstitutionRule>>("config_compatibility")
                ->value;

        // load config files supplied via --load
        for (auto const &file : load_configs)
        {
            if (!boost::filesystem::exists(file))
            {
                if (cli.misc_config.has("ignore_nonexistent_config") &&
                    cli.misc_config.opt_bool("ignore_nonexistent_config"))
                {
                    continue;
                }
                else
                {
                    boost::nowide::cerr << "No such file: " << file << std::endl;
                    return false;
                }
            }
            auto config = std::make_unique<LoadFileAsRead>();
            ConfigSubstitutions config_substitutions;
            try
            {
                config_substitutions = config->load(file, config_substitution_rule);
            }
            catch (std::exception &ex)
            {
                boost::nowide::cerr << "Error while reading config file \"" << file << "\": " << ex.what() << std::endl;
                return false;
            }

            adopt_printer_technology(printer_technology, *config);

            print_config_substitutions(config_substitutions, file);

            load_files.push_back(LoadFile{file, std::move(config)});
        }
    }

    // than apply other options from full print config if any is provided by prifiles set

    if (has_full_config_from_profiles(cli))
    {
        DynamicPrintConfig config;
        // load config from profiles set
        std::string errors = Luminary::load_full_print_config(
            cli.input_config.opt_string("print-profile"),
            cli.input_config.option<ConfigOptionStrings>("material-profile")->values,
            cli.input_config.opt_string("printer-profile"), config, printer_technology);
        if (!errors.empty())
        {
            boost::nowide::cerr << "Error while loading config from profiles: " << errors << std::endl;
            return false;
        }

        adopt_printer_technology(printer_technology, config);

        config.normalize_fdm();

        // The profiles are the base the --load files are laid over
        print_config = std::move(config);
    }

    return true;
}

// Each --load file, in order, is a set of overrides laid over what is loaded before it: the profiles or the
// project, then the earlier files. Its whole-config upgrades read that configuration too, so a key the file does not
// carry keeps the value it had there, as a command-line override would. With nothing under it (no profiles, no project
// config), the first file is upgraded as a whole profile. Its normalization keeps that configuration's extruder count
// in the settings spiral vase turns off.
static bool apply_load_files(DynamicPrintConfig &print_config, std::vector<LoadFile> &load_files)
{
    for (const LoadFile &file : load_files)
    {
        try
        {
            PrintConfigDef::handle_legacy_composite(*file.config, print_config);
        }
        catch (std::exception &ex)
        {
            boost::nowide::cerr << "Error while reading config file \"" << file.path << "\": " << ex.what()
                                << std::endl;
            return false;
        }
        file.config->normalize_fdm(print_config);
        print_config.apply(*file.config);
        // A file's z_offset with no build plate list of its own, over a configuration that has one, is the installed
        // plate's offset for this run
        if (apply_z_offset_layer(print_config, *file.config))
            DBG_COUNT_LOAD("Z_OFFSET_OVERRIDE_APPLIED");
    }
    return true;
}

static bool process_input_files(std::vector<Model> &models, DynamicPrintConfig &print_config,
                                PrinterTechnology &printer_technology, Data &cli)
{
    for (const std::string &file : cli.input_files)
    {
        if (boost::starts_with(file, "preflight://"))
        {
            continue;
        }
        if (!boost::filesystem::exists(file))
        {
            boost::nowide::cerr << "No such file: " << file << std::endl;
            return false;
        }

        Model model;
        try
        {
            if (has_full_config_from_profiles(cli) || !FileReader::is_project_file(file))
            {
                // we have full banch of options from profiles set
                // so, just load a geometry
                model = FileReader::load_model(file);
            }
            else
            {
                // load model and configuration from the file
                DynamicPrintConfig config;
                ConfigSubstitutionContext config_substitutions_ctxt(
                    cli.misc_config
                        .option<ConfigOptionEnum<ForwardCompatibilitySubstitutionRule>>("config_compatibility")
                        ->value);
                boost::optional<Semver> generator_version;

                // No version gate on the console path: a project written by a newer build still loads.
                model = FileReader::load_model_with_config(file, &config, &config_substitutions_ctxt, generator_version,
                                                           FileReader::LoadAttribute::AddDefaultInstances);
                // A newer version may store settings this version does not read, or reads differently
                if (generator_version && *generator_version > Semver(PREFLIGHT_VERSION))
                {
                    DBG_COUNT_LOAD("PROJECT_FROM_NEWER_VERSION");
                    boost::nowide::cerr << "Warning: " << file << " was saved by preFlight "
                                        << generator_version->to_string() << ", which is newer than this version ("
                                        << PREFLIGHT_VERSION << "). Some of its settings may be missing or print "
                                        << "differently." << std::endl;
                }

                adopt_printer_technology(printer_technology, config);

                print_config_substitutions(config_substitutions_ctxt.substitutions, file);

                // config is applied with print_config loaded before
                config += std::move(print_config);
                print_config = std::move(config);
            }

            // If model for slicing is loaded from 3mf file, then its geometry has to be used and arrange couldn't be apply for this model.
            if (FileReader::is_project_file(file) &&
                (!cli.transform_config.has("dont_arrange") || !cli.transform_config.opt_bool("dont_arrange")))
            {
                //So, check a state of "dont_arrange" parameter and set it to true, if its value is false.
                cli.transform_config.set_key_value("dont_arrange", new ConfigOptionBool(true));
            }
        }
        catch (std::exception &e)
        {
            // The ordinary reader refuses a calibration file with a sentence of its own; the code that names the
            // refusal stands before it
            if (is_calibration_3mf(file))
                boost::nowide::cerr << CalibrationCode::calibration_as_plain_input << ": " << e.what() << std::endl;
            else
                boost::nowide::cerr << file << ": " << e.what() << std::endl;
            return false;
        }
        if (model.objects.empty())
        {
            boost::nowide::cerr << "Error: file is empty: " << file << std::endl;
            ++cli.empty_input_files;
            continue;
        }
        models.push_back(model);
    }

    return true;
}

static bool finalize_print_config(DynamicPrintConfig &print_config, PrinterTechnology &printer_technology,
                                  const Data &cli, size_t &capped_extruders)
{
    // Apply command line options to a more specific DynamicPrintConfig which provides normalize()
    // (command line options override --load files or congiguration which is loaded prom profiles)
    print_config.apply(cli.overrides_config, true);
    // --z-offset over a configuration with a build plate list is the installed plate's offset for this run
    if (apply_z_offset_layer(print_config, cli.overrides_config))
        DBG_COUNT_LOAD("Z_OFFSET_OVERRIDE_APPLIED");
    // Normalizing after importing the 3MFs / AMFs
    print_config.normalize_fdm();
    // The GUI's extruder cap, applied to the assembled config
    capped_extruders = Preset::cap_extruders(print_config);

    // preFlight prints FFF only. A project or profile asking for another technology is counted and
    // read as FFF, so the file still loads and slices. The --export-sla action is refused outright
    // elsewhere, because that is a request for a capability rather than an old file.
    if (printer_technology != ptFFF)
    {
        if (printer_technology != ptUnknown)
            DBG_COUNT_LOAD("PRINTER_TECHNOLOGY_SLA_REJECTED");
        printer_technology = ptFFF;
    }
    print_config.option<ConfigOptionEnum<PrinterTechnology>>("printer_technology", true)->value = printer_technology;

    // The installed bed type's name and Z offset, resolved after the last apply, so a stale offset a
    // project or the command line carries is replaced, and a z_offset beside the list is set to 0. The
    // console is a loader: it counts.
    resolve_bed_type_into(print_config, true);
    // The nozzle list and each extruder's installed nozzle agree, after the last apply, so an identity
    // the command line changed has its entry. A list seeded for a file that carried none counts nothing.
    {
        const NozzleResolution nozzles = normalize_nozzles_into(print_config);
        for (size_t i = 0; i < nozzles.added; ++i)
            DBG_COUNT_LOAD("NOZZLE_ADDED_FOR_FACTS");
        for (size_t i = 0; i < nozzles.full; ++i)
            DBG_COUNT_LOAD("NOZZLE_LIST_FULL");
        for (size_t i = 0; i < nozzles.rejected; ++i)
            DBG_COUNT_LOAD("NOZZLES_RECORD_REJECTED");
        for (size_t i = 0; i < nozzles.out_of_range; ++i)
            DBG_COUNT_LOAD("NOZZLE_FACT_OUT_OF_RANGE");
        for (size_t i = 0; i < nozzles.current_kept; ++i)
            DBG_COUNT_LOAD("NOZZLE_CURRENT_IDENTIFIER_KEPT");
    }

    FullPrintConfig fff_print_config;
    fff_print_config.apply(print_config, true);
    print_config.apply(fff_print_config, true);

    // The extruders on which a filament's high-flow value will replace a standard one, counted on a
    // copy of the complete config: Print::apply resolves its own copy, and this config keeps the
    // profile's values for the G-code trailer
    {
        DynamicPrintConfig resolved = print_config;
        const size_t extruders = resolve_high_flow_overrides_into(resolved);
        for (size_t i = 0; i < extruders; ++i)
            DBG_COUNT_LOAD("HIGH_FLOW_OVERRIDE_APPLIED");
    }

    // validate print configuration
    std::string validity = print_config.validate();
    if (!validity.empty())
    {
        boost::nowide::cerr << "Error: The composite configuration is not valid: " << validity << std::endl;
        return false;
    }

    return true;
}

// The values a calibration run commits, as the window commits what is typed and chosen: --cal-set as typed into the
// parameter's field, --cal-variant, --cal-extruder and --cal-build as chosen. --cal-extruder counts from 1, the
// committed values from 0. A malformed option value is refused as the command line parser refuses one.
static bool calibration_committed_from_cli(const Data &cli, CalibrationCommitted &committed)
{
    if (cli.input_config.has("cal_set"))
        for (const std::string &assignment : cli.input_config.option<ConfigOptionStrings>("cal_set")->values)
        {
            const size_t equals = assignment.find('=');
            if (equals == std::string::npos || equals == 0 || equals + 1 == assignment.size())
            {
                boost::nowide::cerr << "Invalid value supplied for --cal-set" << std::endl;
                return false;
            }
            CalibrationParamValue param;
            param.id = assignment.substr(0, equals);
            param.edited = true;
            // A text that is not one finite number, whole, is committed as text, as a field holds what was typed
            const std::string text = assignment.substr(equals + 1);
            std::istringstream stream(text);
            stream.imbue(std::locale::classic());
            double value = 0.;
            stream >> value;
            if (!stream.fail() && stream.eof() && std::isfinite(value))
                param.value = value;
            else
                param.text = text;
            // A parameter given twice keeps the last value, as a field typed twice does
            std::erase_if(committed.params,
                          [&param](const CalibrationParamValue &other) { return other.id == param.id; });
            committed.params.push_back(std::move(param));
        }
    if (cli.input_config.has("cal_variant"))
        committed.variant = cli.input_config.opt_string("cal_variant");
    if (cli.input_config.has("cal_extruder"))
    {
        const int extruder = cli.input_config.opt_int("cal_extruder");
        if (extruder < 1)
        {
            boost::nowide::cerr << "Invalid value supplied for --cal-extruder" << std::endl;
            return false;
        }
        committed.extruder = extruder - 1;
    }
    // Held to the builds of the file's entries once the file is read
    if (cli.input_config.has("cal_build"))
        committed.build = cli.input_config.opt_string("cal_build");
    return true;
}

// --calibration: the file is read by the calibration reader alone, never by the ordinary one. A refused file is one
// line of its cause and the lines of the counters, and nothing is built.
static bool read_calibration_file(const Data &cli, std::shared_ptr<const CalibrationRecipe> &recipe)
{
    const std::string path = cli.input_config.opt_string("calibration");
    const CalibrationFileResult loaded = load_calibration_file(path, calibration_supported_tests());
    if (loaded.refused)
    {
        print_calibration_cause("refused", *loaded.refused);
        print_calibration_counters();
        return false;
    }
    if (!loaded.file || !loaded.file->recipe)
    {
        boost::nowide::cerr << "Error: " << path << " could not be read as a calibration test." << std::endl;
        return false;
    }
    recipe = loaded.file->recipe;
    return true;
}

// --cal-build names a build that an entry of the file's by_flavor has, and is refused before anything is built
// otherwise. The empty text is refused too: an entry with no build is every build of its flavors, not an id.
static bool calibration_build_in_file(const Data &cli, const CalibrationRecipe &file)
{
    if (!cli.input_config.has("cal_build"))
        return true;
    const std::string &build = cli.input_config.opt_string("cal_build");
    if (!build.empty() && std::any_of(file.in_force.begin(), file.in_force.end(),
                                      [&build](const CalibrationRecipeInForce &entry) { return entry.build == build; }))
        return true;
    boost::nowide::cerr << "Invalid value supplied for --cal-build" << std::endl;
    return false;
}

// The plate of a calibration run is the model the builder makes from the committed values and the presets as they
// are, by the one sequence the window runs. It is the only model of the run.
static bool build_calibration_plate(std::vector<Model> &models, const DynamicPrintConfig &print_config,
                                    std::shared_ptr<const CalibrationRecipe> recipe,
                                    const CalibrationCommitted &committed)
{
    Model &model = models.emplace_back();
    update_calibration(model, std::move(recipe), committed, print_config);
    if (!model.calibration())
    {
        boost::nowide::cerr << "Error: preFlight could not build a calibration test from this file." << std::endl;
        models.pop_back();
        return false;
    }
    return true;
}

bool load_calibration_fixture(const std::string &path, const Data &cli, DynamicPrintConfig &config)
{
    const ForwardCompatibilitySubstitutionRule config_substitution_rule =
        cli.misc_config.option<ConfigOptionEnum<ForwardCompatibilitySubstitutionRule>>("config_compatibility")->value;
    PrinterTechnology printer_technology = ptUnknown;
    std::vector<LoadFile> load_files;
    auto file_config = std::make_unique<LoadFileAsRead>();
    ConfigSubstitutions config_substitutions;
    try
    {
        config_substitutions = file_config->load(path, config_substitution_rule);
    }
    catch (std::exception &ex)
    {
        boost::nowide::cerr << "Error while reading config file \"" << path << "\": " << ex.what() << std::endl;
        return false;
    }
    adopt_printer_technology(printer_technology, *file_config);
    print_config_substitutions(config_substitutions, path);
    load_files.push_back(LoadFile{path, std::move(file_config)});

    config.clear();
    if (!apply_load_files(config, load_files))
        return false;
    // No option of the command line is laid over a fixture
    const Data no_options;
    size_t capped_extruders = 0;
    return finalize_print_config(config, printer_technology, no_options, capped_extruders);
}

bool load_print_data(std::vector<Model> &models, DynamicPrintConfig &print_config,
                     PrinterTechnology &printer_technology, Data &cli)
{
    // A calibration run's committed values are read before anything is loaded
    const bool calibration_run = cli.input_config.has("calibration");
    CalibrationCommitted calibration_committed;
    if (calibration_run && !calibration_committed_from_cli(cli, calibration_committed))
        return false;

    std::vector<LoadFile> load_files;
    if (!load_print_config(print_config, printer_technology, cli, load_files))
        return false;

    // A calibration run reads its file with the calibration reader and has no other input file
    std::shared_ptr<const CalibrationRecipe> calibration_recipe;
    if (calibration_run)
    {
        if (!read_calibration_file(cli, calibration_recipe) || !calibration_build_in_file(cli, *calibration_recipe))
            return false;
    }
    else if (!process_input_files(models, print_config, printer_technology, cli))
        return false;

    if (!apply_load_files(print_config, load_files))
        return false;

    size_t capped_extruders = 0;
    if (!finalize_print_config(print_config, printer_technology, cli, capped_extruders))
        return false;

    if (capped_extruders > 0)
    {
        size_t reset = 0;
        for (Model &model : models)
            reset += model.reset_extruders_above(MAX_EXTRUDERS);
        boost::nowide::cerr << "Warning: the printer has " << capped_extruders
                            << " extruders; preFlight supports up to " << MAX_EXTRUDERS << ". Extruders "
                            << MAX_EXTRUDERS + 1 << " to " << capped_extruders << " were removed, and " << reset
                            << " object and part assignments to them now use the default extruder." << std::endl;
    }

    // The test is built once the presets are final: the resolver reads them as they are
    if (calibration_recipe &&
        !build_calibration_plate(models, print_config, std::move(calibration_recipe), calibration_committed))
        return false;

    return true;
}

bool is_needed_post_processing(const DynamicPrintConfig &print_config)
{
    if (print_config.has("post_process"))
    {
        const std::vector<std::string> &post_process = print_config.opt<ConfigOptionStrings>("post_process")->values;
        if (!post_process.empty())
        {
            boost::nowide::cout << "\nA post-processing script has been detected in the config data:\n\n";
            for (const std::string &s : post_process)
            {
                boost::nowide::cout << "> " << s << "\n";
            }
            boost::nowide::cout << "\nContinue(Y/N) ? ";
            char in;
            boost::nowide::cin >> in;
            if (in != 'Y' && in != 'y')
                return true;
        }
    }

    return false;
}

} // namespace Luminary::CLI