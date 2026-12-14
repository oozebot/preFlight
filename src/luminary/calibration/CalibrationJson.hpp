///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "CalibrationCodes.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/text/Json.hpp"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Luminary
{

// What the recipe's parser and the calibration file's reader share, defined once so that a rule of the reader changes
// in one place: the JSON read with its test for a member name written twice, and the cleaning of a displayed string.
// Only those two sources include it.
namespace CalibrationJson
{

using Json = nlohmann::ordered_json;

// The deepest nesting of objects and arrays a recipe or a translation part may contain
constexpr size_t MAX_DEPTH = 16;

// The caps of the displayed strings, in characters. A translation is cut to the cap of the string it translates.
constexpr size_t CAP_LABEL = 80; // a title, a label, a unit, an option's label
constexpr size_t CAP_SUMMARY = 240;
constexpr size_t CAP_TEXT = 600; // an instruction, a reading text, a field of a credit

// The path of a field: members joined by points, an entry of a list by its index. A name from outside is a token.
inline std::string member(const std::string &path, std::string_view name)
{
    return path.empty() ? calibration_token(name) : path + "." + calibration_token(name);
}

inline std::string item(const std::string &path, size_t index)
{
    return path + "[" + std::to_string(index) + "]";
}

inline size_t utf8_length(unsigned char lead)
{
    return lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
}

// A control character of C0, C1 or DEL starts at text[i]
inline bool control_at(const std::string &text, size_t i, size_t length)
{
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    return lead < 0x20 || lead == 0x7F ||
           (lead == 0xC2 && length == 2 && static_cast<unsigned char>(text[i + 1]) < 0xA0);
}

// A displayed string: control characters removed, then cut to its cap in characters. Counted once when it changes.
// The one site of CAL_STRING_CLEANED: an inline function, so the parser and the reader share it and its counter.
inline std::string clean(const std::string &text, size_t cap)
{
    std::string out;
    size_t characters = 0;
    bool changed = false;
    for (size_t i = 0; i < text.size();)
    {
        const size_t length = std::min(text.size() - i, utf8_length(static_cast<unsigned char>(text[i])));
        if (control_at(text, i, length))
        {
            changed = true;
            i += length;
            continue;
        }
        if (characters == cap)
        {
            changed = true;
            break;
        }
        out.append(text, i, length);
        ++characters;
        i += length;
    }
    if (changed)
        DBG_COUNT_LOAD("CAL_STRING_CLEANED");
    return out;
}

// Finds the first member name written twice in one object, by the parse callback: the parsed value keeps only one
class DuplicateFinder
{
public:
    void on(Json::parse_event_t event, const Json &parsed)
    {
        switch (event)
        {
        case Json::parse_event_t::object_start:
        case Json::parse_event_t::array_start:
        {
            Frame frame;
            frame.object = event == Json::parse_event_t::object_start;
            frame.path = child_path();
            m_frames.push_back(std::move(frame));
            break;
        }
        case Json::parse_event_t::object_end:
        case Json::parse_event_t::array_end:
            if (!m_frames.empty())
                m_frames.pop_back();
            break;
        case Json::parse_event_t::key:
            if (!m_frames.empty() && parsed.is_string())
            {
                Frame &frame = m_frames.back();
                const std::string &key = parsed.get_ref<const std::string &>();
                if (!frame.keys.insert(key).second && !m_found)
                    m_found = member(frame.path, key);
                frame.key = key;
            }
            break;
        case Json::parse_event_t::value:
            if (!m_frames.empty() && !m_frames.back().object)
                ++m_frames.back().count;
            break;
        }
    }

    const std::optional<std::string> &found() const { return m_found; }

private:
    struct Frame
    {
        bool object = false;
        std::string path;
        std::set<std::string> keys;
        std::string key;
        size_t count = 0;
    };

    std::string child_path()
    {
        if (m_frames.empty())
            return std::string();
        Frame &parent = m_frames.back();
        return parent.object ? member(parent.path, parent.key) : item(parent.path, parent.count++);
    }

    std::vector<Frame> m_frames;
    std::optional<std::string> m_found;
};

// What reading a JSON text found, in the order it is tested
enum class JsonRead
{
    Read,
    TooDeep,  // nested deeper than MAX_DEPTH, counted on the text before it is parsed
    NotJson,  // the parser refused it
    Duplicate // an object has the same member name twice
};

// Reads a JSON text: its depth first, then the parse, with the parse callback watching for a member name written twice
// in one object. root is used only when the result is Read; duplicate is set for Duplicate, to the member's path.
inline JsonRead read_json(std::string_view text, Json &root, std::string &duplicate)
{
    if (json_nesting_depth(text) > MAX_DEPTH)
        return JsonRead::TooDeep;
    DuplicateFinder finder;
    try
    {
        root = Json::parse(
            text.begin(), text.end(),
            [&finder](int, Json::parse_event_t event, Json &parsed)
            {
                finder.on(event, parsed);
                return true;
            },
            false);
    }
    catch (const Json::exception &)
    {
        return JsonRead::NotJson;
    }
    if (root.is_discarded())
        return JsonRead::NotJson;
    if (finder.found())
    {
        duplicate = *finder.found();
        return JsonRead::Duplicate;
    }
    return JsonRead::Read;
}

} // namespace CalibrationJson

} // namespace Luminary
