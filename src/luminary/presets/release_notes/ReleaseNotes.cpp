///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ReleaseNotes.hpp"

#include <algorithm>
#include <exception>
#include <ios>
#include <sstream>
#include <utility>

#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/optional.hpp>

#include "nlohmann/json.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"

namespace Luminary
{

namespace
{

// Every language falls back to this one, and an entry without it is skipped
const char *const FALLBACK_LANGUAGE = "en";

std::vector<ReleaseNote> file_missing(const std::string &source, const char *why)
{
    DBG_COUNT_LOAD("RELEASE_NOTES_FILE_MISSING");
    BOOST_LOG_TRIVIAL(error) << "Release notes: " << source << " " << why << "; no release note is shown";
    return {};
}

std::vector<ReleaseNote> file_invalid(const std::string &source, const std::string &why)
{
    DBG_COUNT_LOAD("RELEASE_NOTES_FILE_INVALID");
    BOOST_LOG_TRIVIAL(error) << "Release notes: " << source << " is not valid (" << why
                             << "); no release note is shown";
    return {};
}

void entry_skipped(const std::string &source, size_t index, const std::string &why)
{
    DBG_COUNT_LOAD("RELEASE_NOTES_ENTRY_SKIPPED");
    BOOST_LOG_TRIVIAL(warning) << "Release notes: entry " << index << " of " << source << " skipped: " << why;
}

// The reason an entry cannot be used, or empty when `note` holds it
std::string read_entry(const nlohmann::json &entry, ReleaseNote &note)
{
    if (!entry.is_object())
        return "not an object";
    const auto version_it = entry.find("version");
    if (version_it == entry.end() || !version_it->is_string())
        return "no version string";
    const std::string &version_text = version_it->get_ref<const std::string &>();
    const boost::optional<Semver> version = Semver::parse(version_text);
    if (!version)
        return "the version \"" + version_text + "\" does not parse";
    if (version->prerelease() != nullptr || version->metadata() != nullptr)
        return "the version \"" + version_text + "\" carries a prerelease or metadata suffix";
    const auto text_it = entry.find("text");
    if (text_it == entry.end() || !text_it->is_object())
        return "no text object";
    note.version = *version;
    note.text.clear();
    // A language whose text is not a string, or is empty, is left out and falls back like a missing one
    for (auto it = text_it->begin(); it != text_it->end(); ++it)
        if (it->is_string() && !it->get_ref<const std::string &>().empty())
            note.text.emplace(it.key(), it->get<std::string>());
    if (note.text.find(FALLBACK_LANGUAGE) == note.text.end())
        return "no English text (text.en)";
    return {};
}

std::vector<ReleaseNote> parse_notes(const std::string &json, const std::string &source)
{
    nlohmann::json root;
    try
    {
        root = nlohmann::json::parse(json);
    }
    catch (const nlohmann::json::exception &e)
    {
        return file_invalid(source, e.what());
    }
    if (!root.is_object())
        return file_invalid(source, "the top level is not an object");
    const auto notes_it = root.find("notes");
    if (notes_it == root.end() || !notes_it->is_array())
        return file_invalid(source, "no \"notes\" array");

    std::vector<ReleaseNote> notes;
    size_t index = 0;
    for (const nlohmann::json &entry : *notes_it)
    {
        ReleaseNote note;
        if (const std::string why = read_entry(entry, note); !why.empty())
            entry_skipped(source, index, why);
        else
            notes.push_back(std::move(note));
        ++index;
    }
    return notes;
}

// Stable, so two entries of one version keep their file order
std::vector<ReleaseNote> in_version_order(std::vector<ReleaseNote> notes)
{
    std::stable_sort(notes.begin(), notes.end(),
                     [](const ReleaseNote &a, const ReleaseNote &b) { return a.version < b.version; });
    return notes;
}

} // namespace

std::vector<ReleaseNote> load_release_notes(const std::string &path)
{
    // Reading the notes never stops the start: every failure is an empty list
    try
    {
        boost::nowide::ifstream file(path, std::ios::in | std::ios::binary);
        if (!file)
            return file_missing(path, "cannot be opened");
        std::ostringstream content;
        content << file.rdbuf();
        if (file.bad())
            return file_missing(path, "cannot be read");
        return parse_notes(content.str(), path);
    }
    catch (const std::exception &e)
    {
        return file_invalid(path, e.what());
    }
    catch (...)
    {
        return file_invalid(path, "unknown exception");
    }
}

std::vector<ReleaseNote> parse_release_notes(const std::string &json)
{
    try
    {
        return parse_notes(json, "the release notes text");
    }
    catch (const std::exception &e)
    {
        return file_invalid("the release notes text", e.what());
    }
    catch (...)
    {
        return file_invalid("the release notes text", "unknown exception");
    }
}

std::vector<ReleaseNote> select_release_notes(const std::vector<ReleaseNote> &notes, const Semver &seen,
                                              const Semver &running)
{
    const Semver from = release_of(seen);
    const Semver to = release_of(running);
    std::vector<ReleaseNote> shown;
    for (const ReleaseNote &note : notes)
        if (from < note.version && note.version <= to)
            shown.push_back(note);
    return in_version_order(std::move(shown));
}

std::vector<ReleaseNote> release_notes_of(const std::vector<ReleaseNote> &notes, const Semver &running)
{
    const Semver release = release_of(running);
    std::vector<ReleaseNote> shown;
    for (const ReleaseNote &note : notes)
        if (note.version == release)
            shown.push_back(note);
    return shown;
}

ReleaseNotesSeen release_notes_seen(const std::string &stored, const Semver &previous, bool has_user_printers,
                                    const Semver &running)
{
    if (!stored.empty())
    {
        if (const boost::optional<Semver> parsed = Semver::parse(stored))
            return {release_of(*parsed), false};
        DBG_COUNT_LOAD("RELEASE_NOTES_SEEN_INVALID");
        BOOST_LOG_TRIVIAL(warning) << "release_notes_seen \"" << stored << "\" is not a version; set again";
    }
    if (previous.valid())
        return {release_of(previous), true};
    if (has_user_printers)
        return {Semver(0, 0, 0), true};
    return {release_of(running), true};
}

const std::string &release_note_text(const ReleaseNote &note, const std::string &language)
{
    static const std::string none;
    if (const auto it = note.text.find(language); it != note.text.end())
        return it->second;
    // The part before '_' is the language's own text too (ru_RU reads ru, en_US reads en)
    if (const std::string prefix = language.substr(0, language.find('_')); prefix != language)
        if (const auto it = note.text.find(prefix); it != note.text.end())
            return it->second;

    // Only English shown for another language is a fallback
    DBG_COUNT_LOAD("RELEASE_NOTES_LANG_FALLBACK");
    const auto it = note.text.find(FALLBACK_LANGUAGE);
    if (it == note.text.end())
    {
        BOOST_LOG_TRIVIAL(warning) << "Release notes " << note.version.to_string() << ": no text for language \""
                                   << language << "\" and no English text";
        return none;
    }
    BOOST_LOG_TRIVIAL(info) << "Release notes " << note.version.to_string() << ": no text for language \"" << language
                            << "\", shown in English";
    return it->second;
}

Semver release_of(const Semver &version)
{
    return Semver(version.maj(), version.min(), version.patch());
}

} // namespace Luminary
