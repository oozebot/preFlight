///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace Luminary
{

// The text a second instance sends to the running one: { "type" : "<type>" , "data" : "<data>"}.
// For the CLI type the data is the command line, which the receiver splits with unescape_strings_cstyle.
struct InstanceMessage
{
    std::string type;
    std::string data;
};

// The message types a receiver handles.
inline constexpr char INSTANCE_MESSAGE_TYPE_CLI[] = "CLI";
inline constexpr char INSTANCE_MESSAGE_TYPE_STORE_READ[] = "STORE_READ";

// The largest message a receiver accepts and a sender hands over, in bytes of UTF-8. A Windows command line
// holds at most 32767 UTF-16 units, and the worst escaping (a control character written as \u00xx) makes
// that under 200 KB of message, so no Windows launch comes near it. A Linux or macOS command line can be
// longer; a sender whose message exceeds the limit does not hand it over and opens its files itself.
inline constexpr size_t INSTANCE_MESSAGE_MAX_BYTES = size_t(1) << 20;

// The deepest JSON nesting a receiver parses. A message the sender composes is one flat object.
inline constexpr size_t INSTANCE_MESSAGE_MAX_DEPTH = 64;

// Why a received message was dropped. Any local process can send one, so the receiver trusts none of it.
enum class InstanceMessageFault
{
    None,
    Empty,     // no text, or a CLI message naming no argument after the executable path
    Oversize,  // above INSTANCE_MESSAGE_MAX_BYTES
    Malformed, // not the message layout, or a buffer that cannot hold a message
};

// Empty for 0 bytes, Oversize above INSTANCE_MESSAGE_MAX_BYTES, None otherwise.
InstanceMessageFault check_instance_message_size(size_t bytes);

// A message that arrives as a buffer of UTF-16 units (Windows WM_COPYDATA), checked before any of it is read.
// Malformed for a null buffer or an odd byte count, Empty for 0 bytes or a buffer whose first unit is NUL,
// Oversize when the buffer is larger than a message of INSTANCE_MESSAGE_MAX_BYTES and its NUL terminator can
// be (every UTF-16 unit is at least one byte of UTF-8). Otherwise units is the count up to the first NUL or
// the buffer's end, whichever comes first; the sender writes the text and one NUL terminator.
InstanceMessageFault check_utf16_instance_buffer(const void *data, size_t bytes, size_t &units);

// A received message checked and parsed: the size check above, then one JSON object nested no deeper than
// INSTANCE_MESSAGE_MAX_DEPTH, with a string "type" naming a handled type and a string "data". Anything else
// is Malformed, with the reason in error. The property tree keeps no scalar type, so a number, true, false
// or null arrives as its own text; none of those can name a file.
InstanceMessageFault read_instance_message(const std::string &message, InstanceMessage &out, std::string &error);

// The arguments after the executable path in a CLI message's data, in order. Every sender ends the data with
// ';', so the list ends with one empty element and a launch with no file names exactly that one. Malformed
// when the data does not split or holds a NUL byte; Empty when nothing follows the executable path.
InstanceMessageFault instance_cli_arguments(const std::string &data, std::vector<std::string> &arguments,
                                            std::string &error);

// Bumps the counter of a dropped message's fault (INSTANCE_MESSAGE_EMPTY, INSTANCE_MESSAGE_OVERSIZE or
// INSTANCE_MESSAGE_MALFORMED) and returns its name for the log line; for None it counts nothing and returns "".
const char *count_instance_message_fault(InstanceMessageFault fault);

// JSON string escaping: backslash and double quote get a backslash, control characters below 0x20 become
// \n, \r, \t or \u00xx. Every other byte, UTF-8 sequences included, is copied unchanged.
std::string escape_json_string(std::string_view text);

// The message text with type and data JSON-escaped.
std::string compose_instance_message(const std::string &type, const std::string &data);

// The data of a CLI message: each argument as escape_strings_cstyle writes a one-element list (quoted when it
// is empty or holds a space, tab, semicolon, double quote, backslash or line break), each followed by ';'.
// unescape_strings_cstyle reads the arguments back in order, then one empty element for the final ';'.
std::string encode_instance_arguments(const std::vector<std::string> &arguments);

// Reads type and data from a message; a missing key leaves its field empty. Returns false when the text is
// not valid JSON or nests deeper than read_json_bounded allows, with the parser's message in error. A
// receiver calls read_instance_message, which adds the checks a message from an untrusted sender needs.
bool parse_instance_message(const std::string &message, InstanceMessage &out, std::string &error);

} // namespace Luminary
