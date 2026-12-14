///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <string>

#include "luminary/presets/preset/ProfileIntake.hpp"

class wxWindow;

namespace DSKY
{

// Asks the user what to do with an imported profile whose name the user's profile existing_name already has: Replace
// (the default), Keep Both or Skip, with a box that applies the answer to every later profile that already exists.
// Closing the window answers Skip for this profile alone.
Luminary::ProfileClashAnswer ask_profile_exists(wxWindow *parent, const std::string &existing_name);

} // namespace DSKY
