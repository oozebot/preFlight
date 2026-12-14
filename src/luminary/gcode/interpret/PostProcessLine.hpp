///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <deque>
#include <string>
#include <string_view>

namespace Luminary
{

// The line with exactly one trailing line feed. A line that ends in a line feed with no carriage
// return before it is returned as it is: the view is the input's own bytes and `kept` is not touched.
// Any other line is copied into a new string at the end of `kept`, without the carriage returns that
// stand directly before its line feed and with one line feed, and the view is that string. A returned
// view is valid as long as the input's buffer and `kept` are: a deque never moves a string it holds.
inline std::string_view line_with_lf_end(std::string_view input, std::deque<std::string> &kept)
{
    const bool has_lf = !input.empty() && input.back() == '\n';
    const std::size_t end = input.size() - (has_lf ? 1 : 0);
    std::size_t body = end;
    while (body > 0 && input[body - 1] == '\r')
        --body;
    if (has_lf && body == end)
        return input;

    std::string &line = kept.emplace_back();
    line.assign(input.data(), body);
    line.push_back('\n');
    return line;
}

} // namespace Luminary
