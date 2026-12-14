///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ProfileIntake.hpp"

#include <cstring>
#include <string>
#include <utility>

#include <boost/log/trivial.hpp>

#include "luminary/core/diagnostics/DebugCounters.hpp"

namespace Luminary
{

namespace
{

// The steps of the cleaning that changed a name in a way the user can see
struct CleaningSteps
{
    bool symbol = false;
    bool control = false;
    bool encoding = false;
    bool suffix = false;
    bool device = false;
    bool length = false;

    bool any() const { return symbol || control || encoding || suffix || device || length; }

    // The steps as the log line names them, separated by commas
    std::string reasons() const
    {
        std::string out;
        auto add = [&out](bool taken, const char *reason)
        {
            if (!taken)
                return;
            if (!out.empty())
                out += ',';
            out += reason;
        };
        add(symbol, "symbol");
        add(control, "control");
        add(encoding, "encoding");
        add(suffix, "suffix");
        add(device, "device");
        add(length, "length");
        return out;
    }
};

bool is_control_byte(unsigned char byte)
{
    return byte < 0x20 || byte == 0x7F;
}

// The bytes the cleaning removes from either end of a name
bool is_end_byte(unsigned char byte)
{
    return byte == ' ' || is_control_byte(byte);
}

// The text with A to Z in lower case and every other byte as it is
std::string lower_case(const std::string &text)
{
    std::string out = text;
    for (char &c : out)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return out;
}

// The byte length of the well-formed UTF-8 character that starts at `pos`, 0 when the byte there starts none: a
// stray continuation byte, a cut or overlong sequence, a surrogate or a value above U+10FFFF
size_t utf8_character_length(const std::string &text, size_t pos)
{
    const unsigned char lead = static_cast<unsigned char>(text[pos]);
    if (lead < 0x80)
        return 1;
    size_t length = 0;
    unsigned char second_min = 0x80;
    unsigned char second_max = 0xBF;
    if (lead >= 0xC2 && lead <= 0xDF)
        length = 2;
    else if (lead >= 0xE0 && lead <= 0xEF)
    {
        length = 3;
        if (lead == 0xE0)
            second_min = 0xA0;
        else if (lead == 0xED)
            second_max = 0x9F;
    }
    else if (lead >= 0xF0 && lead <= 0xF4)
    {
        length = 4;
        if (lead == 0xF0)
            second_min = 0x90;
        else if (lead == 0xF4)
            second_max = 0x8F;
    }
    else
        return 0;
    if (pos + length > text.size())
        return 0;
    for (size_t k = 1; k < length; ++k)
    {
        const unsigned char byte = static_cast<unsigned char>(text[pos + k]);
        const unsigned char low = k == 1 ? second_min : 0x80;
        const unsigned char high = k == 1 ? second_max : 0xBF;
        if (byte < low || byte > high)
            return 0;
    }
    return length;
}

void trim_end_blanks(std::string &text)
{
    while (!text.empty() && text.back() == ' ')
        text.pop_back();
}

// Cuts the text at a character boundary so it holds at most max_characters characters and max_bytes bytes; a byte
// that starts no character counts as one. Returns true when it cut.
bool cut_to_limits(std::string &text, size_t max_characters, size_t max_bytes)
{
    size_t characters = 0;
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t length = utf8_character_length(text, pos);
        if (length == 0)
            length = 1;
        if (characters + 1 > max_characters || pos + length > max_bytes)
        {
            text.resize(pos);
            return true;
        }
        ++characters;
        pos += length;
    }
    return false;
}

// The byte length of the Windows device name the name starts with, 0 for none. The device is the part of the name
// before its first dot, blanks at that part's end ignored, letter case ignored: CON, PRN, AUX, NUL, or COM or LPT
// followed by one digit or by a superscript 1, 2 or 3.
size_t device_name_length(const std::string &name)
{
    std::string part = lower_case(name.substr(0, name.find('.')));
    trim_end_blanks(part);
    if (part == "con" || part == "prn" || part == "aux" || part == "nul")
        return 3;
    if (part.compare(0, 3, "com") != 0 && part.compare(0, 3, "lpt") != 0)
        return 0;
    const std::string number = part.substr(3);
    if (number.size() == 1 && number[0] >= '0' && number[0] <= '9')
        return 4;
    if (number == "\xC2\xB9" || number == "\xC2\xB2" || number == "\xC2\xB3")
        return 5;
    return 0;
}

// Puts "_" straight after a device name the name starts with, so its file is a file and not the device
void mark_device_name(std::string &name, CleaningSteps &steps)
{
    const size_t length = device_name_length(name);
    if (length == 0)
        return;
    name.insert(length, 1, '_');
    steps.device = true;
}

CleanedProfileName clean_name(const std::string &outside_name, CleaningSteps &steps)
{
    // Blanks and control bytes at either end are removed
    size_t first = 0;
    size_t last = outside_name.size();
    while (first < last && is_end_byte(static_cast<unsigned char>(outside_name[first])))
        ++first;
    while (last > first && is_end_byte(static_cast<unsigned char>(outside_name[last - 1])))
        --last;
    const std::string trimmed = outside_name.substr(first, last - first);

    // Each unusable symbol, control byte and byte that is not UTF-8 becomes "_", so the name is valid UTF-8 from here
    // on. The name shown after "renamed from" keeps the symbols, shows a control byte as a blank and a byte that is
    // not UTF-8 as the replacement character, so the line stays readable.
    const char *symbols = unusable_profile_name_symbols();
    std::string name;
    std::string shown;
    for (size_t pos = 0; pos < trimmed.size();)
    {
        const unsigned char byte = static_cast<unsigned char>(trimmed[pos]);
        const size_t length = utf8_character_length(trimmed, pos);
        if (length == 0)
        {
            name += '_';
            shown += "\xEF\xBF\xBD";
            steps.encoding = true;
            ++pos;
        }
        else if (length == 1 && is_control_byte(byte))
        {
            name += '_';
            shown += ' ';
            steps.control = true;
            ++pos;
        }
        else if (length == 1 && std::strchr(symbols, char(byte)) != nullptr)
        {
            name += '_';
            shown += char(byte);
            steps.symbol = true;
            ++pos;
        }
        else
        {
            name.append(trimmed, pos, length);
            shown.append(trimmed, pos, length);
            pos += length;
        }
    }

    // The brackets of the modified suffix's word, in the session's language and as written, become "_", so the name
    // is never read as a modified profile's
    const std::string &suffix = PresetCollection::get_suffix_modified();
    const size_t open = suffix.find('(');
    const size_t close = suffix.rfind(')');
    if (open != std::string::npos && close != std::string::npos && close > open)
    {
        const std::string word = suffix.substr(open, close - open + 1);
        for (size_t at = name.find(word); at != std::string::npos; at = name.find(word, at + word.size()))
        {
            name[at] = '_';
            name[at + word.size() - 1] = '_';
            steps.suffix = true;
        }
    }

    mark_device_name(name, steps);

    // A name over either limit is cut at a character boundary and loses the blanks at its end. A cut can leave a
    // device name alone ("CON" followed by blanks), so the device is checked again, and a cleaned name stays clean.
    if (cut_to_limits(name, profile_name_max_characters, profile_name_max_bytes))
    {
        steps.length = true;
        trim_end_blanks(name);
        mark_device_name(name, steps);
    }

    CleanedProfileName cleaned;
    cleaned.name = std::move(name);
    cleaned.shown_from = std::move(shown);
    cleaned.visibly_changed = steps.any();
    return cleaned;
}

const char *type_word(Preset::Type type)
{
    switch (type)
    {
    case Preset::TYPE_PRINT:
        return "print";
    case Preset::TYPE_FILAMENT:
        return "filament";
    case Preset::TYPE_PRINTER:
        return "printer";
    case Preset::TYPE_PHYSICAL_PRINTER:
        return "physical_printer";
    default:
        return "other";
    }
}

// One line for a counted event of a decision: the type, the reason and the name the profile is stored under, or for
// a profile that is not stored, the user's profile it met. The name the bundle gave is never logged.
void log_decision_event(const char *counter, Preset::Type type, const std::string &reason,
                        const ProfileIntakeDecision &decision)
{
    const bool stored = decision.action == ProfileIntakeDecision::Action::Store;
    const char *action = "protected";
    if (stored)
        action = "stored";
    else if (decision.action == ProfileIntakeDecision::Action::Skip)
        action = "skipped";
    BOOST_LOG_TRIVIAL(info) << "Profile import: " << counter << " type=" << type_word(type) << " reason=" << reason
                            << " " << action << "=\"" << (stored ? decision.name : decision.taken_by) << "\"";
}

// One site for the numbered names of decide and number, so the counter has one meaning
void count_numbered(Preset::Type type, const char *reason, const ProfileIntakeDecision &decision)
{
    DBG_COUNT_LOAD("PROFILE_NAME_NUMBERED");
    log_decision_event("PROFILE_NAME_NUMBERED", type, reason, decision);
}

} // namespace

const char *unusable_profile_name_symbols()
{
    return "<>[]:/\\|?*\"";
}

CleanedProfileName clean_profile_name(const std::string &outside_name)
{
    CleaningSteps steps;
    return clean_name(outside_name, steps);
}

std::string numbered_profile_name(const std::string &name, unsigned number)
{
    const std::string suffix = " (" + std::to_string(number) + ")";
    std::string base = name;
    if (cut_to_limits(base, profile_name_max_characters - suffix.size(), profile_name_max_bytes - suffix.size()))
        trim_end_blanks(base);
    return base + suffix;
}

ProfileIntake::ProfileIntake(std::string untitled_name, ProfileClashQuestion ask)
    : m_untitled_name(clean_profile_name(untitled_name).name), m_ask(std::move(ask))
{
    if (m_untitled_name.empty())
        m_untitled_name = "Untitled";
}

std::string ProfileIntake::first_free_number(const std::set<std::string> &given, const std::string &base,
                                             const ProfileNameLookup &lookup) const
{
    // Both tests are against finite sets, so a free number is always found
    for (unsigned number = 2;; ++number)
    {
        std::string candidate = numbered_profile_name(base, number);
        if (given.count(lower_case(candidate)) != 0)
            continue;
        if (!lookup || lookup(candidate).state == ProfileNameState::Free)
            return candidate;
    }
}

ProfileIntakeDecision ProfileIntake::decide(Preset::Type type, const std::string &outside_name,
                                            const ProfileNameLookup &lookup)
{
    CleaningSteps steps;
    const CleanedProfileName cleaned = clean_name(outside_name, steps);
    const bool untitled = cleaned.name.empty();
    const std::string name = untitled ? m_untitled_name : cleaned.name;
    std::set<std::string> &given = m_given[type];

    ProfileIntakeDecision decision;
    // Why the name was numbered, null when it was not
    const char *numbered_reason = nullptr;
    // How a replaced profile was matched when its name is not the one given, null when it was not
    const char *case_reason = nullptr;
    auto store_numbered = [&](const std::string &base, const char *reason)
    {
        decision.action = ProfileIntakeDecision::Action::Store;
        decision.name = first_free_number(given, base, lookup);
        numbered_reason = reason;
    };

    if (given.count(lower_case(name)) != 0)
        store_numbered(name, "same_import");
    else
    {
        const ProfileNameVerdict verdict = lookup ? lookup(name) : ProfileNameVerdict();
        switch (verdict.state)
        {
        case ProfileNameState::Free:
            decision.action = ProfileIntakeDecision::Action::Store;
            decision.name = name;
            break;
        case ProfileNameState::Occupied:
            // taken_by is the file's path when no preset owns the file, else the external preset's name
            store_numbered(name, verdict.taken_by.find_first_of("/\\") != std::string::npos ? "file" : "external");
            break;
        case ProfileNameState::Protected:
            if (untitled)
                store_numbered(name, "untitled");
            else
            {
                decision.action = ProfileIntakeDecision::Action::Protected;
                decision.taken_by = verdict.taken_by;
            }
            break;
        case ProfileNameState::Replaces:
        {
            // The profile it would replace is one this import already stored, which only the file system calls by
            // this name: a second store there would write over it, so it is numbered with no question
            if (given.count(lower_case(verdict.taken_by)) != 0)
            {
                store_numbered(name, "same_import_file");
                break;
            }
            if (untitled)
            {
                store_numbered(name, "untitled");
                break;
            }
            ProfileClashAnswer answer;
            if (m_kept_answer)
                answer = *m_kept_answer;
            else
            {
                if (m_ask)
                    answer = m_ask(verdict.taken_by);
                else
                    answer.choice = ProfileClashChoice::KeepBoth;
                if (answer.for_every_profile)
                    m_kept_answer = answer;
            }
            switch (answer.choice)
            {
            case ProfileClashChoice::Replace:
                decision.action = ProfileIntakeDecision::Action::Store;
                decision.name = verdict.taken_by;
                decision.replaces = true;
                if (verdict.taken_by != name)
                    case_reason = lower_case(verdict.taken_by) == lower_case(name) ? "letters" : "file";
                break;
            case ProfileClashChoice::KeepBoth:
            {
                // The name the question showed, cleaned, which for every clean name is that name
                const std::string base = clean_profile_name(verdict.taken_by).name;
                store_numbered(base.empty() ? name : base, "keep_both");
                break;
            }
            case ProfileClashChoice::Skip:
                decision.action = ProfileIntakeDecision::Action::Skip;
                decision.taken_by = verdict.taken_by;
                break;
            }
            break;
        }
        case ProfileNameState::Unusable:
            // The lookup is asked only about cleaned names, which no verdict calls unusable; the profile is skipped
            BOOST_LOG_TRIVIAL(error) << "Profile import: a " << type_word(type)
                                     << " profile was skipped because the lookup called its cleaned name unusable";
            break;
        }
    }

    if (decision.action == ProfileIntakeDecision::Action::Store)
    {
        given.insert(lower_case(decision.name));
        if (!untitled && decision.name != cleaned.shown_from)
            decision.renamed_from = cleaned.shown_from;
    }

    if (steps.any())
    {
        DBG_COUNT_LOAD("PROFILE_NAME_CLEANED");
        log_decision_event("PROFILE_NAME_CLEANED", type, steps.reasons(), decision);
    }
    if (untitled)
    {
        DBG_COUNT_LOAD("PROFILE_NAME_UNTITLED");
        log_decision_event("PROFILE_NAME_UNTITLED", type, "untitled", decision);
    }
    if (case_reason != nullptr)
    {
        DBG_COUNT_LOAD("PROFILE_NAME_CASE_MATCHED");
        log_decision_event("PROFILE_NAME_CASE_MATCHED", type, case_reason, decision);
    }
    if (numbered_reason != nullptr)
        count_numbered(type, numbered_reason, decision);
    if (decision.action == ProfileIntakeDecision::Action::Protected)
    {
        DBG_COUNT_LOAD("PROFILE_NAME_PROTECTED");
        log_decision_event("PROFILE_NAME_PROTECTED", type, "protected", decision);
    }
    return decision;
}

ProfileIntakeDecision ProfileIntake::number(Preset::Type type, const std::string &outside_name,
                                            const ProfileNameLookup &lookup)
{
    // The cleaning and the untitled name as decide had them; decide already counted those for this profile
    CleaningSteps steps;
    const CleanedProfileName cleaned = clean_name(outside_name, steps);
    const bool untitled = cleaned.name.empty();
    const std::string name = untitled ? m_untitled_name : cleaned.name;
    std::set<std::string> &given = m_given[type];

    ProfileIntakeDecision decision;
    decision.action = ProfileIntakeDecision::Action::Store;
    decision.name = first_free_number(given, name, lookup);
    given.insert(lower_case(decision.name));
    if (!untitled && decision.name != cleaned.shown_from)
        decision.renamed_from = cleaned.shown_from;

    count_numbered(type, "store_refused", decision);
    return decision;
}

} // namespace Luminary
