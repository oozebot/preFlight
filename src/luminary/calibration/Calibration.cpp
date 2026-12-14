///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"
#include "CalibrationCodes.hpp"
#include "CalibrationRows.hpp"

#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/model/scene/Model.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{

Calibration::Calibration(std::shared_ptr<const CalibrationRecipe> recipe, CalibrationCommitted committed,
                         CalibrationResolved resolved, std::vector<CalibrationCause> causes,
                         std::vector<ObjectID> object_ids, std::shared_ptr<const CalibrationRecipe> file)
    : m_recipe(std::move(recipe))
    , m_committed(std::move(committed))
    , m_resolved(std::move(resolved))
    , m_causes(std::move(causes))
    , m_object_ids(std::move(object_ids))
    , m_file(std::move(file))
{
}

const CalibrationRecipe &Calibration::recipe() const
{
    return *m_recipe;
}

const std::shared_ptr<const CalibrationRecipe> &Calibration::recipe_ptr() const
{
    return m_recipe;
}

const CalibrationRecipe &Calibration::file() const
{
    return *file_ptr();
}

const std::shared_ptr<const CalibrationRecipe> &Calibration::file_ptr() const
{
    // A calibration given no file was made from the file's own recipe
    return m_file ? m_file : m_recipe;
}

const CalibrationCommitted &Calibration::committed() const
{
    return m_committed;
}

const CalibrationResolved &Calibration::resolved() const
{
    return m_resolved;
}

const std::vector<CalibrationCause> &Calibration::causes() const
{
    return m_causes;
}

const std::vector<ObjectID> &Calibration::object_ids() const
{
    return m_object_ids;
}

bool Calibration::owns(ObjectID id) const
{
    return std::find(m_object_ids.begin(), m_object_ids.end(), id) != m_object_ids.end();
}

bool Calibration::equal_for_print(const Calibration &other) const
{
    // The file as it was opened: two objects of one test, or one object's file at two versions, print differently
    return m_resolved == other.m_resolved && m_committed == other.m_committed && m_causes == other.m_causes &&
           calibration_offering_id(*m_recipe) == calibration_offering_id(*other.m_recipe) &&
           m_recipe->version == other.m_recipe->version;
}

bool model_holds_calibration_objects(const Model &model)
{
    const CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return false;
    return std::any_of(model.objects.begin(), model.objects.end(),
                       [&calibration](const ModelObject *object) { return calibration->owns(object->id()); });
}

CalibrationPtr calibration_for_print(const Model &model)
{
    const CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return {};
    // A test that built nothing is carried by every print, so that each is refused with its causes
    if (calibration->object_ids().empty() || model_holds_calibration_objects(model))
        return calibration;
    return {};
}

std::shared_ptr<const CalibrationRecipe> calibration_recipe_in_force(
    const std::shared_ptr<const CalibrationRecipe> &file, const DynamicPrintConfig &presets,
    const CalibrationCommitted &committed)
{
    if (file == nullptr)
        return file;
    // The entries that list the printer's flavor, in the file's order; none where the presets have no flavor
    std::vector<const CalibrationRecipeInForce *> entries;
    std::optional<GCodeFlavor> flavor;
    if (const ConfigOption *option = presets.option("gcode_flavor"); option != nullptr && option->type() == coEnum)
        flavor = GCodeFlavor(option->getInt());
    for (const CalibrationRecipeInForce &entry : file->in_force)
        if (flavor && std::find(entry.flavors.begin(), entry.flavors.end(), *flavor) != entry.flavors.end())
            entries.push_back(&entry);
    const auto has_build = [&entries](const std::string &build)
    {
        return !build.empty() &&
               std::any_of(entries.begin(), entries.end(),
                           [&build](const CalibrationRecipeInForce *entry) { return entry->build == build; });
    };
    // A committed build no entry of the flavor has is passed over and kept, as an edited value the recipe in force
    // does not read is
    if (!committed.build.empty() && !has_build(committed.build))
        DBG_COUNT_LOAD("CAL_COMMITTED_NOT_IN_FORCE");
    if (file->in_force.empty())
        return file;
    // A flavor no entry lists takes the first entry's copy, so the body is still built and the test is refused there
    if (entries.empty())
        return file->in_force.front().recipe;

    // The builds the flavor's entries name, and the first of them in the file's order
    std::set<std::string> builds;
    std::string first_named;
    for (const CalibrationRecipeInForce *entry : entries)
        if (!entry->build.empty())
        {
            builds.insert(entry->build);
            if (first_named.empty())
                first_named = entry->build;
        }
    // The build in force is the first of these that an entry of the flavor has
    std::string build;
    std::string from;
    const auto take = [&](const std::string &candidate, const char *source)
    {
        if (build.empty() && has_build(candidate))
        {
            build = candidate;
            from = source;
        }
    };
    take(committed.build, "committed");
    const ConfigOptionFloats *deviation = presets.option<ConfigOptionFloats>("machine_max_junction_deviation");
    if (deviation != nullptr && !deviation->values.empty() && deviation->values.front() > 0.)
        take("junction_deviation", "profile");
    // The firmware's own: junction deviation on Marlin 2, classic jerk on legacy Marlin
    const char *firmware_build = *flavor == gcfMarlinFirmware ? "junction_deviation"
                                 : *flavor == gcfMarlinLegacy ? "classic_jerk"
                                                              : "";
    take(firmware_build, "firmware");
    take(first_named, "file");
    if (from == "file")
        DBG_COUNT_LOAD("CAL_BUILD_FROM_FILE");
    if (from == "file" || (!build.empty() && builds.size() > 1))
        dbg_log(DBG_PERIMETERS, 0., "CALBUILD", "build=%s from=%s", calibration_token(build).c_str(), from.c_str());

    // The copy of the build in force, or of an entry with no build, which is every build of its flavors
    for (const CalibrationRecipeInForce *entry : entries)
        if (entry->build.empty() || entry->build == build)
            return entry->recipe;
    // The reader lets no two listings of a flavor cover one build, and the chain above ends at a build the flavor's
    // entries name, so no file the reader returned comes here
    return file;
}

} // namespace Luminary
