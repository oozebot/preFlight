///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"
#include "CalibrationCodes.hpp"

#include <admesh/stl.h> // indexed_triangle_set

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Luminary
{

class ModelObject;

// ---- typed values (CalibrationPlate.cpp) ------------------------------------------------------

// Reads a number as the user types it into a field of the calibration window: digits, one sign in front, and one
// decimal separator, a point or a comma. The locale is not used, and an exponent or a blank inside the number is
// refused; blanks around it are skipped. Returns nothing for any other text, the empty one included, and for a number
// that is not finite.
std::optional<double> calibration_parse_number(std::string_view text);

// Reads a percent as hundredths: one number as calibration_parse_number reads it, then one percent sign, with blanks
// skipped around the text and before the sign. The value is that number with its decimal point moved two places to the
// left, read as the decimal it then is, so that "1.1%" is the same double as 0.011 typed. Returns nothing for any other
// text, a plain number included. The resolver alone reads it, on a field that takes a percent.
std::optional<double> calibration_parse_percent(std::string_view text);

// The committed values with one field's text put in, as a commit of that field makes them: the entry of id is replaced,
// or added after the others, with edited true. Its value is the number calibration_parse_number reads, with an empty
// text. When it reads none, the entry has the text itself instead, an empty one stored as one blank, and the resolver
// then reports value_not_a_number. Every other entry, the variant, the extruder and the build stay as they are.
CalibrationCommitted calibration_with_typed(const CalibrationCommitted &committed, const std::string &id,
                                            std::string_view text);

// The committed values with one field back at its default: every entry of id removed.
CalibrationCommitted calibration_without(const CalibrationCommitted &committed, const std::string &id);

// ---- the fields a test takes over (CalibrationPlate.cpp) --------------------------------------

struct CalibrationFieldState
{
    std::string key;                                     // a key of one preset
    CalibrationPreset preset = CalibrationPreset::Print; // whose tab and sidebar panel show it
    int extruder = -1; // a filament key, or a printer key set at the test's tool: that tool, from 0
    std::string text;  // the tooltip, in the interface language
    bool operator==(const CalibrationFieldState &) const = default;
};

// One entry for every setting the test sets, on its objects or for its print, in this order and none twice: each key of
// resolved.overrides; the swept setting, when the sweep is SettingByHeight or SettingByCopy; each key of
// resolved.print_overrides, with the preset calibration_print_keys lists for it and, for a key written at the test's
// tool, that tool. A key the row specification shows on no surface gets no entry. Never an entry for
// filament_max_volumetric_flow or its high-flow twin: a speed test's result is typed there. The text says that the
// setting is ignored while the test is open and which value the test uses: a switch as on or off, a choice by its
// translated label, any other value as it is written; for the swept setting, that the test uses a different value in
// each band, or for each object when the sweep is SettingByCopy. A key that is both an override and the swept setting
// gets the swept setting's text. On a drawn test, an override of a key that calibration_drawn_keys marks unused says
// that the test does not use the setting. On a test that sets a state by band, the printer's setting the state takes
// the place of, at the test's tool, gets the swept setting's text, and a filament's retraction override the test
// writes also marks the printer's setting of the same name at that tool.
std::vector<CalibrationFieldState> calibration_field_states(const Calibration &calibration);

// The value a test sets on its objects, as a tooltip and a row of the window show it: a switch as on or off,
// a choice by its translated label, and any other value as the override writes it.
std::string calibration_object_value_text(const CalibrationObjectOverride &entry);

// The value a test sets for its print, the same way: a switch as on or off, a percentage with its sign, any
// other value as its option writes it.
std::string calibration_print_value_text(const CalibrationPrintOverride &entry);

// ---- the notice (CalibrationPlate.cpp) --------------------------------------------------------

struct CalibrationNoticeLine
{
    CalibrationCause cause; // as the check returned it; a cause with an empty code for any other text
    std::string text;       // its sentence in the interface language
};

// One line per cause, in the order given: the sentence calibration_reason_text makes with the calibration's recipe and
// the language. A foreign_object shows the object's own name: it uses the first entry of objects that no earlier line
// has used, that the calibration does not own and whose name, written as a token, matches the cause's token, whatever
// the order of objects. When none matches, the token stays and the counter CAL_NOTICE_NAME_MISSING rises. With
// guard_rose, each not_in_this_build gets the guard's sentence instead of the code's own.
std::vector<CalibrationNoticeLine> calibration_notice_lines(const Calibration &calibration,
                                                            const std::vector<CalibrationCause> &causes,
                                                            const std::vector<CalibrationCheckObject> &objects,
                                                            const std::string &language, bool guard_rose);

// ---- the plate's seal (CalibrationPlate.cpp) --------------------------------------------------

// What the lock forbids changing on the objects the calibration owns, one fact a line, in the order of its object ids.
// Per object: its name; its printable flag; its configuration as serialized, key by key; its height ranges, each with
// its configuration; the size of its layer height profile, or that it has none; the number of its brim points; its
// volumes, each with its type, its triangle and vertex counts, its mesh's volume and bounding box from the mesh's
// statistics, its transformation, its configuration and the kinds of paint it has, if any; its instances, each with the
// nine numbers of its matrix without the offset, rounded to 1e-9, whether its lowest point is on the bed (within the
// 0.001 mm of SINKING_Z_THRESHOLD) or else that height rounded to 0.001 mm, and its printable flag. Then one line for
// the model: the number of per-height custom G-code items of every bed together. Not a fact: an instance's X and Y,
// which the lock lets the user change, and its Z offset, which the application corrects by itself to keep the instance
// on the bed. An object that is not in the model gets one line that says so.
std::vector<std::string> calibration_plate_seal(const Model &model, const Calibration &calibration);

// The first line in which two seals differ, as calibration_token writes it: the line of now, or the line of built when
// now has ended or when that line of now appears later in built. Empty when they are equal.
std::string calibration_seal_difference(const std::vector<std::string> &built, const std::vector<std::string> &now);

// A copy of the calibration with its bands emptied and everything else kept. Stored in the model, it makes the next
// update_calibration build again, as it does after a refused build.
CalibrationPtr calibration_marked_for_rebuild(const Calibration &calibration);

// ---- what the 3D view shows (CalibrationPlate.cpp) --------------------------------------------

enum class CalibrationShown : uint8_t
{
    NotDrawn, // not the body of a drawn test: the view draws the volume's own mesh
    Mesh,     // the beads of the pattern the body was built from
    NoMesh    // a drawn test's body whose pattern gives no mesh: counted, and the view draws the volume's own
};

struct CalibrationShownMesh
{
    CalibrationShown state = CalibrationShown::NotDrawn;
    indexed_triangle_set mesh; // in the volume's coordinates; empty unless state is Mesh
    size_t boxes = 0;          // as DrawnMesh::boxes
};

// What the 3D view draws in the place of a volume's own mesh. For the body of a drawn test's object:
// the beads of the pattern its objects were built from, whatever causes the test holds. It counts
// CAL_SHOWN_FALLBACK once per NoMesh, and nothing else does.
CalibrationShownMesh calibration_shown_mesh(const ModelObject &object, size_t volume);

} // namespace Luminary
