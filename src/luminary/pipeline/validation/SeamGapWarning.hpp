///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <vector>

#include "luminary/gcode/emit/SeamGap.hpp"

namespace Luminary
{

class Print;

// A seam gap wider than the nozzle that prints the loops it shortens or extends. The print's validation reports
// them as one warning token, kSeamGapWideToken followed by one entry for each seam gap that is too wide, the external
// one first, separated by ';'. An entry reads kind,value,unit,gap,nozzle,extruder,source,object.
struct SeamGapWide
{
    bool external = false;
    // The value as written: mm, or a percentage of the nozzle diameter when percent is set
    double value = 0.;
    bool percent = false;
    // The gap in mm the loops get; negative for an overlap
    double gap = 0.;
    double nozzle = 0.;
    // Counted from 0
    unsigned int extruder = 0;
    SeamGapSource source = SeamGapSource::print;
    // The model object's index where the value is the object's own, -1 otherwise
    int object = -1;
};

inline const std::string kSeamGapWideToken{"_SEAM_GAP_WIDE:"};

// For the external seam gap and for the internal one, the case where the gap is widest against the nozzle of the
// extruder printing the perimeters, where it is wider than that nozzle. The external gap is read for every region
// that prints perimeters, the internal one for every region that prints two or more.
std::vector<SeamGapWide> seam_gaps_wider_than_nozzle(const Print &print);

// The warning token for these cases, empty when there are none
std::string seam_gap_wide_token(const std::vector<SeamGapWide> &wide);

// The cases a token carries. Another token gives none; an entry that cannot be read is skipped and counted
// (SEAM_GAP_WIDE_UNREAD).
std::vector<SeamGapWide> read_seam_gap_wide(const std::string &token);

// The warning's sentences for one case, translated. "Did you mean ...%?" ends them where the value was written in mm
// and is above the size at which the setting's field asks the same question.
std::string seam_gap_wide_text(const SeamGapWide &wide);

} // namespace Luminary
