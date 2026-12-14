///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"
#include "CalibrationCodes.hpp"
#include "CalibrationJson.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/format/threemf/3mf.hpp"
#include "luminary/io/zip/miniz_extension.hpp"

#include "nlohmann/json.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

namespace Code = CalibrationCode;

// The JSON read and the displayed strings, shared with the recipe's parser
using CalibrationJson::CAP_LABEL;
using CalibrationJson::CAP_SUMMARY;
using CalibrationJson::CAP_TEXT;
using CalibrationJson::clean;
using CalibrationJson::Json;
using CalibrationJson::JsonRead;
using CalibrationJson::read_json;

// The caps of a calibration file, checked from the archive's directory before anything is inflated
constexpr uint64_t MIB = 1024u * 1024u;
constexpr uint64_t KIB = 1024u;
constexpr uint64_t MAX_FILE_MB = 20;
constexpr mz_uint MAX_ENTRIES = 64;
constexpr uint64_t MAX_RECIPE_KB = 256;
constexpr uint64_t MAX_TRANSLATION_KB = 64;
constexpr uint64_t MAX_MODEL_KB = 32768;
// The most seam paint the model part may carry, all objects together
constexpr uint64_t MAX_PAINT_KB = 1024;

// How far, in mm, a stacked mesh's height may differ from the band height, and a base mesh's height from the skip
constexpr double BAND_HEIGHT_TOLERANCE_MM = 0.001;

// How far, in mm, a vertex of a mesh the recipe uses may lie from the model's origin, measured as a distance
constexpr double MAX_MESH_DISTANCE_MM = 500.;

// The parts a calibration file may contain, compared the way the importer compares part names; any other part is
// dropped
const std::string RECIPE_PART = "Metadata/preFlight_calibration/recipe.json";
const std::string TRANSLATION_FOLDER = "Metadata/preFlight_calibration/i18n/";
const std::string SOURCE_FOLDER = "Metadata/preFlight_calibration/source/";
const std::string MODEL_PART = "3D/3dmodel.model";
const std::string CONTENT_TYPES_PART = "[Content_Types].xml";
const std::string RELATIONSHIPS_PART = "_rels/.rels";

enum class PartKind
{
    Recipe,
    Translation,
    Model,
    Allowed, // the package's own parts and the model's source: never read, not counted
    Dropped
};

struct Part
{
    mz_uint index = 0;
    std::string name;     // as the archive writes it
    std::string language; // a translation's
    uint64_t size = 0;    // the inflated size, as the archive's directory reports it
    PartKind kind = PartKind::Dropped;
};

// A language as the catalog folders spell it: de, pt_BR, zh_CN
bool is_language(const std::string &text)
{
    const auto lower = [](char c)
    {
        return c >= 'a' && c <= 'z';
    };
    const auto upper = [](char c)
    {
        return c >= 'A' && c <= 'Z';
    };
    const size_t base = text.find('_') == std::string::npos ? text.size() : text.find('_');
    if (base < 2 || base > 3 || !std::all_of(text.begin(), text.begin() + base, lower))
        return false;
    if (base == text.size())
        return true;
    return text.size() == base + 3 && upper(text[base + 1]) && upper(text[base + 2]);
}

Part classify(mz_uint index, const std::string &written, uint64_t size)
{
    Part part;
    part.index = index;
    part.name = written;
    part.size = size;
    std::string name = written;
    std::replace(name.begin(), name.end(), '\\', '/');
    if (boost::algorithm::iequals(name, RECIPE_PART))
        part.kind = PartKind::Recipe;
    else if (boost::algorithm::iequals(name, MODEL_PART))
        part.kind = PartKind::Model;
    else if (boost::algorithm::iequals(name, CONTENT_TYPES_PART) || boost::algorithm::iequals(name, RELATIONSHIPS_PART))
        part.kind = PartKind::Allowed;
    else if (name.size() > SOURCE_FOLDER.size() && boost::algorithm::istarts_with(name, SOURCE_FOLDER))
        part.kind = PartKind::Allowed;
    else if (boost::algorithm::istarts_with(name, TRANSLATION_FOLDER) && boost::algorithm::iends_with(name, ".json"))
    {
        const std::string language = name.substr(TRANSLATION_FOLDER.size(),
                                                 name.size() - TRANSLATION_FOLDER.size() - 5);
        if (is_language(language))
        {
            part.kind = PartKind::Translation;
            part.language = language;
        }
    }
    return part;
}

struct Sink
{
    std::string *out = nullptr;
    uint64_t cap = 0;
    bool over = false;
};

size_t write_to_sink(void *opaque, mz_uint64, const void *data, size_t size)
{
    Sink &sink = *static_cast<Sink *>(opaque);
    if (sink.out->size() + size > sink.cap)
    {
        sink.over = true;
        return 0;
    }
    sink.out->append(static_cast<const char *>(data), size);
    return size;
}

enum class Inflated
{
    Read,
    TooLarge,
    Unreadable
};

// Inflates one part and checks its cap as the bytes arrive, whatever size the directory reported
Inflated inflate(mz_zip_archive &archive, const Part &part, uint64_t cap, std::string &out)
{
    out.clear();
    Sink sink{&out, cap, false};
    const bool read = mz_zip_reader_extract_to_callback(&archive, part.index, write_to_sink, &sink, 0) != 0;
    if (sink.over)
        return Inflated::TooLarge;
    return read ? Inflated::Read : Inflated::Unreadable;
}

// Every string of the recipe that a translation part may translate, with its cap; when one English string appears in
// more than one place, it gets the smallest of their caps
std::map<std::string, size_t> translatable(const CalibrationRecipe &recipe)
{
    std::map<std::string, size_t> caps;
    const auto add = [&caps](const std::string &english, size_t cap)
    {
        if (english.empty())
            return;
        const auto [it, inserted] = caps.emplace(english, cap);
        if (!inserted)
            it->second = std::min(it->second, cap);
    };
    add(recipe.title, CAP_LABEL);
    add(recipe.summary, CAP_SUMMARY);
    for (const CalibrationParam &param : recipe.params)
    {
        add(param.label, CAP_LABEL);
        add(param.unit, CAP_LABEL);
        for (const CalibrationOption &option : param.options)
            add(option.label, CAP_LABEL);
    }
    for (const CalibrationVariant &variant : recipe.variants)
        add(variant.label, CAP_LABEL);
    if (recipe.sweep.display)
        add(recipe.sweep.display->unit, CAP_LABEL);
    for (const CalibrationFlavorEntry &entry : recipe.sweep.by_flavor)
        if (entry.display)
            add(entry.display->unit, CAP_LABEL);
    for (const std::string &line : recipe.instructions)
        add(line, CAP_TEXT);
    for (const std::string &line : recipe.read.text)
        add(line, CAP_TEXT);
    if (recipe.model_credit)
        add(recipe.model_credit->changes, CAP_TEXT);
    return caps;
}

// Reads one translation part: a JSON object whose values must all be strings. Keeps each string whose key is a
// translatable string of the recipe, cleaned and cut to its cap.
bool read_translation(const std::string &text, const std::map<std::string, size_t> &caps,
                      std::map<std::string, std::string> &out)
{
    Json root;
    std::string duplicate;
    if (read_json(text, root, duplicate) != JsonRead::Read || !root.is_object())
        return false;
    for (auto it = root.begin(); it != root.end(); ++it)
        if (!it.value().is_string())
            return false;
    for (auto it = root.begin(); it != root.end(); ++it)
    {
        const auto cap = caps.find(it.key());
        if (cap == caps.end())
            continue;
        std::string translation = clean(it.value().get_ref<const std::string &>(), cap->second);
        if (!translation.empty())
            out[it.key()] = std::move(translation);
    }
    return true;
}

CalibrationCause refused(const char *code, std::vector<std::string> args = {})
{
    return CalibrationCause{code, std::move(args)};
}

std::string size_cap_kb(uint64_t kilobytes)
{
    return std::to_string(kilobytes);
}

// The refusal of a seam's spot that lies more than CAL_SEAM_PAST_BOX_MM outside a mesh's box, counted from the box's
// middle, with the first of its numbers that is past it; nothing for a spot within it
std::optional<CalibrationCause> seam_outside(const Vec2d &spot, const CalibrationMesh &mesh)
{
    const Vec3d half = 0.5 * (mesh.highest - mesh.lowest);
    for (int k = 0; k < 2; ++k)
        if (std::fabs(spot[k]) > half[k] + CAL_SEAM_PAST_BOX_MM)
            return refused(Code::unknown_name, {"body.seam", calibration_number_token(spot[k])});
    return std::nullopt;
}

// True where a mesh of the body carries seam paint: its one fixed mesh, its base or its band
bool body_painted(const CalibrationRecipe &recipe)
{
    for (const std::string *name : {&recipe.body.object, &recipe.body.base, &recipe.body.per_band})
        if (const CalibrationMesh *mesh = name->empty() ? nullptr : recipe.mesh(*name);
            mesh != nullptr && !mesh->seam_paint.empty())
            return true;
    return false;
}

// The refusal of an override that moves the wall off the seam paint of the body's mesh; nothing where none does
std::optional<CalibrationCause> override_off_painted_seam(const CalibrationRecipe &recipe)
{
    for (const CalibrationOverride &entry : recipe.overrides)
        if (calibration_moves_wall_off_seam_line(entry.key))
            return refused(Code::object_key_not_allowed, {calibration_token(entry.key)});
    return std::nullopt;
}

// The refusal of a swept setting that moves the wall off the seam paint of the body's mesh, the sweep's own or that of
// any entry by firmware; nothing where none does. It is kept apart from the refusal of an override, as the refusal
// beside a seam spot is in the recipe's reader.
std::optional<CalibrationCause> sweep_off_painted_seam(const CalibrationSweepSpec &sweep)
{
    const auto moves_wall = [](const CalibrationVary &vary)
    {
        return vary.kind == CalibrationVaryKind::Setting && calibration_moves_wall_off_seam_line(vary.name);
    };
    if (moves_wall(sweep.vary))
        return refused(Code::object_key_not_allowed, {calibration_token(sweep.vary.name)});
    for (const CalibrationFlavorEntry &entry : sweep.by_flavor)
        if (moves_wall(entry.vary))
            return refused(Code::object_key_not_allowed, {calibration_token(entry.vary.name)});
    return std::nullopt;
}

// A mesh the recipe uses, with its box taken from the vertices as stored
CalibrationMesh boxed_mesh(const std::string &name, indexed_triangle_set mesh)
{
    CalibrationMesh out;
    out.name = name;
    out.mesh = std::move(mesh);
    if (!out.mesh.vertices.empty())
    {
        out.lowest = out.mesh.vertices.front().cast<double>();
        out.highest = out.lowest;
    }
    for (const stl_vertex &vertex : out.mesh.vertices)
    {
        const Vec3d at = vertex.cast<double>();
        out.lowest = out.lowest.cwiseMin(at);
        out.highest = out.highest.cwiseMax(at);
    }
    return out;
}

CalibrationFileResult read_file(const std::string &path, const CalibrationSupported &supported)
{
    CalibrationFileResult result;

    // The file's size bounds what is read of it
    boost::system::error_code ec;
    const boost::uintmax_t file_size = boost::filesystem::file_size(boost::filesystem::path(path), ec);
    if (ec)
    {
        result.refused = refused(Code::not_a_calibration);
        return result;
    }
    if (file_size > MAX_FILE_MB * MIB)
    {
        const double megabytes = std::ceil(double(file_size) / double(MIB) * 10.) / 10.;
        result.refused = refused(Code::file_too_large,
                                 {calibration_number_token(megabytes), std::to_string(MAX_FILE_MB)});
        return result;
    }

    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!open_zip_reader(&archive, path))
    {
        result.refused = refused(Code::not_a_calibration);
        return result;
    }
    struct Closer
    {
        mz_zip_archive &archive;
        ~Closer() { close_zip_reader(&archive); }
    } closer{archive};

    // The archive's directory: its entries, the recipe once, each part's inflated size within its cap
    const mz_uint entries = mz_zip_reader_get_num_files(&archive);
    if (entries > MAX_ENTRIES)
    {
        result.refused = refused(Code::archive_too_many_entries,
                                 {std::to_string(entries), std::to_string(MAX_ENTRIES)});
        return result;
    }
    std::vector<Part> parts;
    for (mz_uint i = 0; i < entries; ++i)
    {
        mz_zip_archive_file_stat stat;
        if (!mz_zip_reader_file_stat(&archive, i, &stat))
        {
            result.refused = refused(Code::not_a_calibration);
            return result;
        }
        // A folder entry carries nothing
        if (stat.m_is_directory)
            continue;
        parts.push_back(classify(i, stat.m_filename, stat.m_uncomp_size));
    }
    const auto recipes = std::count_if(parts.begin(), parts.end(),
                                       [](const Part &part) { return part.kind == PartKind::Recipe; });
    if (recipes == 0)
    {
        result.refused = refused(Code::not_a_calibration);
        return result;
    }
    if (recipes > 1)
    {
        result.refused = refused(Code::recipe_part_duplicate);
        return result;
    }
    // The meshes are read from one entry
    if (std::count_if(parts.begin(), parts.end(), [](const Part &part) { return part.kind == PartKind::Model; }) > 1)
    {
        result.refused = refused(Code::not_a_calibration);
        return result;
    }
    for (const Part &part : parts)
    {
        const uint64_t cap_kb = part.kind == PartKind::Recipe        ? MAX_RECIPE_KB
                                : part.kind == PartKind::Translation ? MAX_TRANSLATION_KB
                                : part.kind == PartKind::Model       ? MAX_MODEL_KB
                                                                     : 0;
        if (cap_kb != 0 && part.size > cap_kb * KIB)
        {
            result.refused = refused(Code::part_too_large, {calibration_token(part.name), size_cap_kb(cap_kb)});
            return result;
        }
    }

    // The recipe
    const Part &recipe_part = *std::find_if(parts.begin(), parts.end(),
                                            [](const Part &part) { return part.kind == PartKind::Recipe; });
    std::string text;
    const Inflated recipe_read = inflate(archive, recipe_part, MAX_RECIPE_KB * KIB, text);
    if (recipe_read == Inflated::TooLarge)
    {
        result.refused = refused(Code::part_too_large,
                                 {calibration_token(recipe_part.name), size_cap_kb(MAX_RECIPE_KB)});
        return result;
    }
    if (recipe_read == Inflated::Unreadable)
    {
        result.refused = refused(Code::recipe_malformed, {"json", "-"});
        return result;
    }
    CalibrationRecipeResult parsed = parse_calibration_recipe(text, supported);
    if (parsed.refused || parsed.recipe == nullptr)
    {
        result.refused = parsed.refused ? *parsed.refused : refused(Code::recipe_malformed, {"json", "-"});
        return result;
    }

    // The translations, each limited to the strings of the recipe that may be translated
    auto recipe = std::make_shared<CalibrationRecipe>(*parsed.recipe);
    const std::map<std::string, size_t> caps = translatable(*recipe);
    std::set<std::string> languages;
    for (const Part &part : parts)
    {
        if (part.kind != PartKind::Translation)
            continue;
        const std::string language = calibration_token(part.language);
        if (!languages.insert(part.language).second)
        {
            result.refused = refused(Code::translation_malformed, {language});
            return result;
        }
        const Inflated read = inflate(archive, part, MAX_TRANSLATION_KB * KIB, text);
        if (read == Inflated::TooLarge)
        {
            result.refused = refused(Code::part_too_large,
                                     {calibration_token(part.name), size_cap_kb(MAX_TRANSLATION_KB)});
            return result;
        }
        std::map<std::string, std::string> strings;
        if (read == Inflated::Unreadable || !read_translation(text, caps, strings))
        {
            result.refused = refused(Code::translation_malformed, {language});
            return result;
        }
        if (!strings.empty())
            recipe->translations[part.language] = std::move(strings);
    }

    // A model body or an anchor whose object is the empty text names no object, so it is refused from the recipe alone,
    // with no argument because there is no name to show. The parser takes a model body only with object or per_band
    // written, so both empty means the one written is empty.
    const bool unnamed_body = recipe->body.kind == CalibrationBodyKind::Model && recipe->body.object.empty() &&
                              recipe->body.per_band.empty();
    const bool unnamed_anchor = recipe->labels && recipe->labels->anchor && recipe->labels->anchor->object.empty();
    if (unnamed_body || unnamed_anchor)
    {
        result.refused = refused(Code::model_mesh_missing);
        return result;
    }

    // A number is anchored on the body's own object: the stacked mesh, or the one fixed mesh. An anchor on any other
    // object is refused here, from the recipe alone, so that the model part of such a file is never inflated.
    const std::string &own_object = recipe->body.per_band.empty() ? recipe->body.object : recipe->body.per_band;
    if (recipe->labels && recipe->labels->anchor && recipe->labels->anchor->object != own_object)
    {
        result.refused = refused(Code::recipe_malformed, {"structure", "labels.anchor.object"});
        return result;
    }

    // The meshes the recipe uses, each asked for once. If the recipe uses none, the model part is never inflated.
    std::vector<std::string> names;
    const auto ask = [&names](const std::string &name)
    {
        if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end())
            names.push_back(name);
    };
    ask(recipe->body.object);
    ask(recipe->body.base);
    ask(recipe->body.per_band);
    if (recipe->labels && recipe->labels->anchor)
        ask(recipe->labels->anchor->object);
    if (!names.empty())
    {
        CalibrationMeshesResult read = load_calibration_meshes(path, names, MAX_MODEL_KB * KIB, MAX_PAINT_KB * KIB);
        // A read that is not refused must return one mesh and one list of seam paint per name
        if (read.refused || read.meshes.size() != names.size() || read.seam_paint.size() != names.size())
        {
            result.refused = read.refused ? *read.refused : refused(Code::not_a_calibration);
            return result;
        }
        for (size_t i = 0; i < names.size(); ++i)
        {
            CalibrationMesh mesh = boxed_mesh(names[i], std::move(read.meshes[i]));
            mesh.seam_paint = std::move(read.seam_paint[i]);
            recipe->meshes.push_back(std::move(mesh));
        }
        for (size_t i = 0; i < read.objects_passed_over; ++i)
            DBG_COUNT_LOAD("CAL_MODEL_OBJECT_PASSED_OVER");

        // A mesh with a vertex farther from the origin than MAX_MESH_DISTANCE_MM is refused as too large or too far off
        // center. It is tested after the model part's own refusals and before the heights, so a vertex far along Z is
        // refused for its distance and not for the height it gives the mesh.
        const double max_squared = MAX_MESH_DISTANCE_MM * MAX_MESH_DISTANCE_MM;
        for (const CalibrationMesh &mesh : recipe->meshes)
            for (const stl_vertex &vertex : mesh.mesh.vertices)
                if (vertex.cast<double>().squaredNorm() > max_squared)
                {
                    result.refused = refused(Code::model_out_of_range,
                                             {calibration_token(mesh.name),
                                              calibration_number_token(MAX_MESH_DISTANCE_MM)});
                    return result;
                }

        // Where a mesh of the body carries seam paint, the paint is the body's seam line: the recipe gives it no spot,
        // and names no key that moves the wall off the paint, swept or as an override
        if (body_painted(*recipe))
        {
            if (!recipe->body.seams.empty())
            {
                result.refused = refused(Code::recipe_malformed, {"structure", "body.seam"});
                return result;
            }
            std::optional<CalibrationCause> off = sweep_off_painted_seam(recipe->sweep);
            if (!off)
                off = override_off_painted_seam(*recipe);
            if (off)
            {
                result.refused = std::move(*off);
                return result;
            }
        }

        // Each seam spot on one fixed mesh is held to the mesh's box, which the recipe alone does not know; the first
        // spot past it is refused
        if (!recipe->body.seams.empty() && !recipe->body.object.empty())
            if (const CalibrationMesh *fixed = recipe->mesh(recipe->body.object))
                for (const Vec2d &spot : recipe->body.seams)
                    if (std::optional<CalibrationCause> outside = seam_outside(spot, *fixed))
                    {
                        result.refused = std::move(*outside);
                        return result;
                    }

        // A stacked body's band is its mesh's height
        if (!recipe->body.per_band.empty())
        {
            const CalibrationMesh *stacked = recipe->mesh(recipe->body.per_band);
            if (stacked == nullptr)
            {
                result.refused = refused(Code::not_a_calibration);
                return result;
            }
            const double height = stacked->highest.z() - stacked->lowest.z();
            if (std::fabs(recipe->sweep.band_mm - height) > BAND_HEIGHT_TOLERANCE_MM)
            {
                auto [band, model] = calibration_compared_tokens(recipe->sweep.band_mm, height);
                result.refused = refused(Code::band_not_mesh_height, {std::move(band), std::move(model)});
                return result;
            }
        }

        // A base mesh is as tall as the skip, tested after the band's height. Only its height is tested: a base that
        // does not lie under the band is not refused.
        if (!recipe->body.base.empty())
        {
            const CalibrationMesh *base = recipe->mesh(recipe->body.base);
            if (base == nullptr)
            {
                result.refused = refused(Code::not_a_calibration);
                return result;
            }
            const double height = base->highest.z() - base->lowest.z();
            if (std::fabs(recipe->sweep.skip_mm - height) > BAND_HEIGHT_TOLERANCE_MM)
            {
                auto [skip, model] = calibration_compared_tokens(recipe->sweep.skip_mm, height);
                result.refused = refused(Code::skip_not_base_height, {std::move(skip), std::move(model)});
                return result;
            }
        }
    }

    // The recipes in force are made from the whole recipe, so that each copy has the translations and the meshes
    recipe->in_force = calibration_in_force_copies(*recipe);

    // Every part off the allowlist is dropped and counted
    CalibrationFile file;
    file.recipe = std::move(recipe);
    for (const Part &part : parts)
        if (part.kind == PartKind::Dropped)
        {
            DBG_COUNT_LOAD("CAL_PART_DROPPED");
            ++file.parts_dropped;
        }
    result.file = std::move(file);
    return result;
}

} // namespace

CalibrationFileResult load_calibration_file(const std::string &path, const CalibrationSupported &supported)
{
    CalibrationFileResult result;
    try
    {
        result = read_file(path, supported);
    }
    catch (const std::exception &)
    {
        // A file whose reading fails past the reader's own tests is not opened
        result = CalibrationFileResult{};
        result.refused = refused(Code::not_a_calibration);
    }
    if (result.refused)
    {
        DBG_COUNT_LOAD("CAL_RECIPE_REJECTED");
        result.file.reset();
    }
    return result;
}

} // namespace Luminary
