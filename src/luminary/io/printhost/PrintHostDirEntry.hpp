///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace Luminary
{
// One entry of a folder on a print host.
struct PrintHostDirEntry
{
    std::string name; // valid UTF-8, never empty
    bool is_dir = false;
    std::uint64_t size = 0; // 0 for a folder
    // Seconds since 1970-01-01T00:00:00. When modified_is_utc is false the host sent no offset and
    // the value is its wall-clock time read as if it were UTC; it is shown as is, not converted.
    std::optional<std::int64_t> modified;
    bool modified_is_utc = false;
};
} // namespace Luminary
