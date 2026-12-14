///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <vector>

#include "MsgDialog.hpp"
#include "luminary/presets/release_notes/ReleaseNotes.hpp"

namespace DSKY
{

// Release notes: a bold version line and the text in the current language per note.
// Startup: the notes since the last release the user dismissed, under a lead line that says why the dialog stops
// the user. ShowModal returns wxID_OK for Dismiss (the notes are seen) and wxID_CANCEL for Cancel (they show again
// at the next start).
// Review: the running release's notes the user asked to read again, with no lead line and a single Close button;
// the result means nothing.
class ReleaseNotesDialog : public MsgDialog
{
public:
    enum class Mode
    {
        Startup,
        Review
    };

    ReleaseNotesDialog(wxWindow *parent, const std::vector<Luminary::ReleaseNote> &notes, Mode mode);
    ReleaseNotesDialog(ReleaseNotesDialog &&) = delete;
    ReleaseNotesDialog(const ReleaseNotesDialog &) = delete;
    ReleaseNotesDialog &operator=(ReleaseNotesDialog &&) = delete;
    ReleaseNotesDialog &operator=(const ReleaseNotesDialog &) = delete;
    virtual ~ReleaseNotesDialog() = default;
};

} // namespace DSKY
