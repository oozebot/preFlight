///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "luminary/presets/preset/Preset.hpp"

namespace Luminary
{

// The characters a profile name may not hold, as the Save dialog lists them
const char *unusable_profile_name_symbols();

// A profile name holds at most this many UTF-8 characters and this many bytes, so its file's name and the name of
// the file a save writes beside it stay within what every file system takes
inline constexpr size_t profile_name_max_characters = 100;
inline constexpr size_t profile_name_max_bytes = 200;

// A name brought in from outside, made usable as a profile name
struct CleanedProfileName
{
    // The usable name, empty when only blanks were given
    std::string name;
    // The given name as the results show it after "renamed from": its ends trimmed, each control character shown as
    // a blank and each byte that is not UTF-8 as the replacement character
    std::string shown_from;
    // True when the user can see the change: a symbol, a control character or a byte that is not UTF-8 was
    // replaced, the modified suffix or a device name was changed, or the name was shortened. Trimmed ends alone do
    // not count.
    bool visibly_changed = false;
};

// Trims blanks and control characters at either end, puts "_" in place of each unusable symbol, control character
// and byte that is not UTF-8 and of the brackets of the modified suffix, puts "_" after a Windows device name, and
// shortens a name over either limit at a character boundary. Cleaning a cleaned name changes nothing.
CleanedProfileName clean_profile_name(const std::string &outside_name);

// "name (number)", with the name shortened so the whole stays within both limits
std::string numbered_profile_name(const std::string &name, unsigned number);

enum class ProfileClashChoice
{
    Replace,
    KeepBoth,
    Skip
};

// The user's answer when a profile's name is already taken. With for_every_profile set, the answer is kept for
// every later clash of the same import.
struct ProfileClashAnswer
{
    ProfileClashChoice choice = ProfileClashChoice::Skip;
    bool for_every_profile = false;
};

// Asks the user what to do with a profile whose name is existing_name
using ProfileClashQuestion = std::function<ProfileClashAnswer(const std::string &existing_name)>;
// Says what a name meets in the collection a profile goes to
using ProfileNameLookup = std::function<ProfileNameVerdict(const std::string &name)>;

// What an import does with one profile
struct ProfileIntakeDecision
{
    enum class Action
    {
        Store,
        Skip,
        Protected
    } action = Action::Skip;
    std::string name;         // Store: the name to store under
    bool replaces = false;    // Store: the user's profile of that name is replaced
    std::string renamed_from; // Store: the name shown after "renamed from", empty when no such line is shown
    std::string taken_by;     // Protected and Skip: the profile the user already has
};

// Decides the name of each profile of one import. It keeps the answer the user gave for every later clash and, for
// each type, the names it gave out, so two profiles of one import never get one name.
class ProfileIntake
{
public:
    // untitled_name is cleaned here; when nothing is left of it, a profile with no name is called "Untitled"
    ProfileIntake(std::string untitled_name, ProfileClashQuestion ask);

    // Cleans the name and decides whether the profile is stored, and under which name, skipped or protected
    ProfileIntakeDecision decide(Preset::Type type, const std::string &outside_name, const ProfileNameLookup &lookup);
    // For a profile whose store refused the name decide gave it: the next numbered name, with no question
    ProfileIntakeDecision number(Preset::Type type, const std::string &outside_name, const ProfileNameLookup &lookup);

private:
    // The first of "base (2)", "base (3)", ... that this intake has not given out for the type and the lookup calls
    // free
    std::string first_free_number(const std::set<std::string> &given, const std::string &base,
                                  const ProfileNameLookup &lookup) const;

    std::string m_untitled_name;
    ProfileClashQuestion m_ask;
    // The answer the user gave for every later clash, once given
    std::optional<ProfileClashAnswer> m_kept_answer;
    // For each type, the names this intake gave out, in lower case
    std::map<Preset::Type, std::set<std::string>> m_given;
};

} // namespace Luminary
