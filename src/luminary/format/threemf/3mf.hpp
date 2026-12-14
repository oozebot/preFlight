///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2022 Enrico Turri @enricoturri1966, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Tomáš Mészáros @tamasmeszaros
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/core/Semver.hpp"
#include "luminary/calibration/Calibration.hpp"
#include "admesh/stl.h"
#include <boost/optional/optional.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
namespace Luminary
{

class Model;
struct ConfigSubstitutionContext;
class DynamicPrintConfig;
struct ThumbnailData;

// True when a 3MF's Application metadata says preFlight saved it ("preFlight-" followed by the version), whether or
// not the version can be read.
bool is_preflight_application(const std::string &application);
// The version in a preFlight Application tag. None for another application's tag and for a missing or unreadable
// version.
boost::optional<Semver> preflight_application_version(const std::string &application);

// Info extracted from a 3mf file's metadata without fully loading it.
struct ProjectFileInfo
{
    bool has_config = false;                 // contains Slic3r_PE.config
    bool saved_by_preflight = false;         // the Application tag names preFlight, even with an unreadable version
    std::optional<Semver> generator_version; // preFlight version, if saved by preFlight and the version is readable
    std::string generator_application;       // raw Application metadata tag (e.g. "OrcaSlicer-2.3.1")
};

// Inspect 3mf archive headers to determine origin and whether it contains config.
extern ProjectFileInfo is_project_3mf(const std::string &);

// Tells a calibration file from a project. True when the archive holds an entry named
// Metadata/preFlight_calibration/recipe.json, compared as the importer compares part names: backslashes as slashes,
// case ignored. False for a file that is not an archive, and false when the test itself fails, which raises
// CAL_FILE_TEST_FAILED. Never throws.
bool is_calibration_3mf(const std::string &path);

struct CalibrationMeshesResult
{
    std::vector<indexed_triangle_set> meshes; // one per name asked, in the order asked
    // one per name asked, in the order asked. The mesh's painted triangles by rising number; none for a mesh with no
    // seam paint.
    std::vector<std::vector<CalibrationPaintedTriangle>> seam_paint;
    size_t objects_passed_over = 0;          // objects of the part that no name asked for
    std::optional<CalibrationCause> refused; // set: no mesh is given
};

// The meshes of a calibration file's model part that names asks for, with their seam paint, or the reason the part
// is refused. Every object of the part is tested, asked for or not, and only those asked for are kept. It is no mode
// of the project importer: build items, metadata and every attribute of a triangle beyond its three indices and its
// seam paint are not taken. The part is fed to the parser as it inflates and is refused once more than max_bytes have
// arrived.
// A triangle's seam paint is its attribute slic3rpe:custom_seam, where the part's <model> element declares
// xmlns:slic3rpe at the address a project's model part gives it. Each text is held to
// TriangleSelector::paint_text_valid, at most CAL_PAINT_DEPTH_MOST splits deep and with the states a seam has. The
// part is refused with recipe_malformed, structure and model.<object>.seam for a text the rule refuses or an empty
// one, for custom_seam under any other prefix or none, for slic3rpe:custom_seam where <model> does not declare the
// prefix or declares it at another address, for the prefix declared on any other element, and where the part's seam
// paint, all objects together, is longer than max_paint_bytes. A declaration outside every object is named model.seam.
CalibrationMeshesResult load_calibration_meshes(const std::string &path, const std::vector<std::string> &names,
                                                uint64_t max_bytes, uint64_t max_paint_bytes);

// Load the content of a 3mf file into the given model and preset bundle. generator_version is the version of preFlight
// that saved the file, none when another application saved it or the version is unreadable.
// A calibration file (is_calibration_3mf) is refused before any part is read: it throws a RuntimeError whose text is
// the translated sentence of calibration_as_plain_input, and the model and the configuration are left as they were
// given.
extern bool load_3mf(const char *path, DynamicPrintConfig &config, ConfigSubstitutionContext &config_substitutions,
                     Model *model, bool check_version, boost::optional<Semver> &generator_version,
                     std::string *generator_application = nullptr, bool *scripts_suppressed = nullptr,
                     bool *post_process_stripped = nullptr);

// Save the given model and the config data contained in the given Print into a 3mf file.
// The model could be modified during the export process if meshes are not repaired or have no shared vertices
// A model that carries a calibration is refused: false, and nothing at the path is opened, written or removed.
extern bool store_3mf(const char *path, Model *model, const DynamicPrintConfig *config, bool fullpath_sources,
                      const ThumbnailData *thumbnail_data = nullptr, bool zip64 = true);

} // namespace Luminary
