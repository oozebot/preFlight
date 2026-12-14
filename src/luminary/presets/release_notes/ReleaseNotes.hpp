///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <map>
#include <string>
#include <vector>

#include "luminary/core/Semver.hpp"

namespace Luminary
{

// One entry of the release notes file: the release it belongs to and its text by language code ("en", "de",
// "pt_BR", ...). The text is shown as it is and never passes through a format call: it holds percent signs.
struct ReleaseNote
{
    Semver version;
    std::map<std::string, std::string> text;
};

// Parses the file; an unreadable or malformed file gives an empty list and logs one error line
std::vector<ReleaseNote> load_release_notes(const std::string &path);
// Same from the JSON text, for the unit tests
std::vector<ReleaseNote> parse_release_notes(const std::string &json);
// The notes to show: seen < note.version <= running, in version order (file order within one version).
// Both bounds count as their release: 1.4.2-rc1 counts as 1.4.2.
std::vector<ReleaseNote> select_release_notes(const std::vector<ReleaseNote> &notes, const Semver &seen,
                                              const Semver &running);
// The notes of the running release only, in file order, whatever was seen: the notes read again from the menu.
// 1.5.0-rc1 counts as 1.5.0.
std::vector<ReleaseNote> release_notes_of(const std::vector<ReleaseNote> &notes, const Semver &running);

// The release whose notes the user has seen, and whether it was derived and still has to be stored
struct ReleaseNotesSeen
{
    Semver seen;
    bool derived{false};
};
// The baseline at start. `stored` is the release_notes_seen key (empty when absent), `previous` the version the
// config held when it was loaded (invalid when there was none). A stored version is kept; a stored value that is
// not a version is counted and derived again. Derived: an upgrade starts from `previous`; without it, user printer
// presets (they outlive a deleted config) start from 0.0.0 so every note shows; a fresh install starts from the
// running version and sees none. The result is always a release: 1.4.2-rc1 counts as 1.4.2.
ReleaseNotesSeen release_notes_seen(const std::string &stored, const Semver &previous, bool has_user_printers,
                                    const Semver &running);
// The text for a language: exact code, then the part before '_', then "en"; empty if none
const std::string &release_note_text(const ReleaseNote &note, const std::string &language);
// The running version with its prerelease and metadata stripped: 1.4.2-rc1 counts as 1.4.2
Semver release_of(const Semver &version);

} // namespace Luminary
