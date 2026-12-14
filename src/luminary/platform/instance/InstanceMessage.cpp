///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "luminary/platform/instance/InstanceMessage.hpp"

#include <algorithm>
#include <exception>
#include <iterator>
#include <utility>

#include <boost/property_tree/ptree.hpp>

#include "luminary/config/model/Config.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/text/Json.hpp"

namespace Luminary
{

std::string escape_json_string(std::string_view text)
{
    static constexpr char hex_digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 8);
    for (const char c : text)
    {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (c == '\\' || c == '"')
        {
            out += '\\';
            out += c;
        }
        else if (c == '\n')
            out += "\\n";
        else if (c == '\r')
            out += "\\r";
        else if (c == '\t')
            out += "\\t";
        else if (byte < 0x20)
        {
            out += "\\u00";
            out += hex_digits[byte >> 4];
            out += hex_digits[byte & 0x0F];
        }
        else
            out += c;
    }
    return out;
}

std::string compose_instance_message(const std::string &type, const std::string &data)
{
    // The layout earlier releases send, so a message with nothing to escape is byte-identical to theirs.
    return "{ \"type\" : \"" + escape_json_string(type) + "\" , \"data\" : \"" + escape_json_string(data) + "\"}";
}

std::string encode_instance_arguments(const std::vector<std::string> &arguments)
{
    std::string data;
    for (const std::string &argument : arguments)
    {
        // A one-element list, so an empty argument is written as "" instead of nothing.
        data += escape_strings_cstyle(std::vector<std::string>{argument});
        data += ';';
    }
    return data;
}

bool parse_instance_message(const std::string &message, InstanceMessage &out, std::string &error)
{
    InstanceMessage parsed;
    try
    {
        boost::property_tree::ptree ptree;
        // Any local process can send a message, so one nested past the default bound is refused before the
        // recursive parser sees it. A valid message is one flat object.
        read_json_bounded(message, ptree);
        if (const auto type = ptree.get_optional<std::string>("type"); type)
            parsed.type = *type;
        if (const auto data = ptree.get_optional<std::string>("data"); data)
            parsed.data = *data;
    }
    catch (const std::exception &e)
    {
        out = InstanceMessage();
        error = e.what();
        return false;
    }
    out = std::move(parsed);
    return true;
}

InstanceMessageFault check_instance_message_size(size_t bytes)
{
    if (bytes == 0)
        return InstanceMessageFault::Empty;
    if (bytes > INSTANCE_MESSAGE_MAX_BYTES)
        return InstanceMessageFault::Oversize;
    return InstanceMessageFault::None;
}

InstanceMessageFault check_utf16_instance_buffer(const void *data, size_t bytes, size_t &units)
{
    units = 0;
    if (data == nullptr || bytes % sizeof(char16_t) != 0)
        return InstanceMessageFault::Malformed;
    if (bytes == 0)
        return InstanceMessageFault::Empty;
    if (bytes > (INSTANCE_MESSAGE_MAX_BYTES + 1) * sizeof(char16_t))
        return InstanceMessageFault::Oversize;
    // The byte count bounds the read; a missing terminator ends the text at the buffer's end.
    const char16_t *first = static_cast<const char16_t *>(data);
    const char16_t *last = first + bytes / sizeof(char16_t);
    units = size_t(std::find(first, last, u'\0') - first);
    return units == 0 ? InstanceMessageFault::Empty : InstanceMessageFault::None;
}

InstanceMessageFault read_instance_message(const std::string &message, InstanceMessage &out, std::string &error)
{
    out = InstanceMessage();
    error.clear();
    const InstanceMessageFault size_fault = check_instance_message_size(message.size());
    if (size_fault == InstanceMessageFault::Empty)
    {
        error = "the message is empty";
        return size_fault;
    }
    if (size_fault == InstanceMessageFault::Oversize)
    {
        error = "the message is " + std::to_string(message.size()) + " bytes, above the limit of " +
                std::to_string(INSTANCE_MESSAGE_MAX_BYTES);
        return size_fault;
    }
    // Refused here rather than by read_json_bounded, whose counter belongs to print host replies.
    if (json_nesting_depth(message) > INSTANCE_MESSAGE_MAX_DEPTH)
    {
        error = "the message nests deeper than " + std::to_string(INSTANCE_MESSAGE_MAX_DEPTH) + " levels";
        return InstanceMessageFault::Malformed;
    }
    boost::property_tree::ptree ptree;
    try
    {
        read_json_bounded(message, ptree, INSTANCE_MESSAGE_MAX_DEPTH);
    }
    catch (const std::exception &e)
    {
        error = e.what();
        return InstanceMessageFault::Malformed;
    }
    // A node with children is an object or an array, not a string.
    const auto type = ptree.get_child_optional("type");
    if (!type || !type->empty())
    {
        error = "the message has no string type";
        return InstanceMessageFault::Malformed;
    }
    if (type->data() != INSTANCE_MESSAGE_TYPE_CLI && type->data() != INSTANCE_MESSAGE_TYPE_STORE_READ)
    {
        error = "the message type is not one this instance handles";
        return InstanceMessageFault::Malformed;
    }
    const auto data = ptree.get_child_optional("data");
    if (!data || !data->empty())
    {
        error = "the message has no string data";
        return InstanceMessageFault::Malformed;
    }
    out.type = type->data();
    out.data = data->data();
    return InstanceMessageFault::None;
}

InstanceMessageFault instance_cli_arguments(const std::string &data, std::vector<std::string> &arguments,
                                            std::string &error)
{
    arguments.clear();
    error.clear();
    // A path with a NUL in it names a different file to the system calls that test and open it.
    if (data.find('\0') != std::string::npos)
    {
        error = "the command line holds a NUL byte";
        return InstanceMessageFault::Malformed;
    }
    std::vector<std::string> split;
    if (!unescape_strings_cstyle(data, split))
    {
        error = "the command line does not split into arguments";
        return InstanceMessageFault::Malformed;
    }
    // The first element is the executable path of the instance that sent the message.
    if (split.size() < 2)
    {
        error = split.empty() ? "the command line is empty" : "the command line names only the executable";
        return InstanceMessageFault::Empty;
    }
    arguments.assign(std::make_move_iterator(split.begin() + 1), std::make_move_iterator(split.end()));
    return InstanceMessageFault::None;
}

const char *count_instance_message_fault(InstanceMessageFault fault)
{
    switch (fault)
    {
    case InstanceMessageFault::Empty:
        DBG_COUNT_LOAD("INSTANCE_MESSAGE_EMPTY");
        return "INSTANCE_MESSAGE_EMPTY";
    case InstanceMessageFault::Oversize:
        DBG_COUNT_LOAD("INSTANCE_MESSAGE_OVERSIZE");
        return "INSTANCE_MESSAGE_OVERSIZE";
    case InstanceMessageFault::Malformed:
        DBG_COUNT_LOAD("INSTANCE_MESSAGE_MALFORMED");
        return "INSTANCE_MESSAGE_MALFORMED";
    case InstanceMessageFault::None:
        break;
    }
    return "";
}

} // namespace Luminary
