///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "DuetFileList.hpp"

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <iterator>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <boost/property_tree/ptree.hpp>

#include "luminary/core/text/Json.hpp"

namespace Luminary
{
namespace PrintHostIO
{

namespace
{

const char *const MALFORMED_REPLY = "malformed reply";

// RepRapFirmware's path buffer holds 120 bytes, the "0:/gcodes/" prefix included.
constexpr std::string_view RRF_GCODES_PREFIX = "0:/gcodes/";
constexpr std::size_t RRF_MAX_PATH_BYTES = 120;

// The first DSF version that decodes a request path once.
constexpr int DSF_DECODES_ONCE_MAJOR = 3;
constexpr int DSF_DECODES_ONCE_MINOR = 7;

bool is_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
           c == '.' || c == '~';
}

// Whole-string integer parses: no sign other than a leading '-', no fraction, no trailing text.
bool parse_int(const std::string &text, int &value)
{
    if (text.empty())
        return false;
    const char *end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    return ec == std::errc() && ptr == end;
}

bool parse_uint64(const std::string &text, std::uint64_t &value)
{
    if (text.empty())
        return false;
    const char *end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    return ec == std::errc() && ptr == end;
}

// Reads the decimal digits at pos into value and moves pos past them. False when pos is not at a
// digit or the number does not fit.
bool read_decimal(const std::string &text, size_t &pos, int &value)
{
    if (pos >= text.size() || text[pos] < '0' || text[pos] > '9')
        return false;
    const char *begin = text.data() + pos;
    const auto [ptr, ec] = std::from_chars(begin, text.data() + text.size(), value);
    if (ec != std::errc())
        return false;
    pos += static_cast<size_t>(ptr - begin);
    return true;
}

char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// Whether text starts with prefix, ignoring ASCII case.
bool starts_with_ignoring_case(const std::string &text, std::string_view prefix)
{
    if (text.size() < prefix.size())
        return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (ascii_lower(text[i]) != ascii_lower(prefix[i]))
            return false;
    return true;
}

bool parse_digits(const std::string &text, size_t pos, size_t count, int &value)
{
    if (pos + count > text.size())
        return false;
    value = 0;
    for (size_t i = pos; i < pos + count; ++i)
    {
        if (text[i] < '0' || text[i] > '9')
            return false;
        value = value * 10 + (text[i] - '0');
    }
    return true;
}

bool is_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int days_in_month(int year, int month)
{
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return month == 2 && is_leap_year(year) ? 29 : days[month - 1];
}

// Days from 1970-01-01 to a date of the proleptic Gregorian calendar.
std::int64_t days_from_civil(std::int64_t y, int m, int d)
{
    y -= m <= 2 ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// The first character after JSON whitespace and an optional UTF-8 byte order mark, or 0.
char first_significant(const std::string &json)
{
    size_t pos = 0;
    if (json.compare(0, 3, "\xEF\xBB\xBF") == 0)
        pos = 3;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n' || json[pos] == '\r'))
        ++pos;
    return pos < json.size() ? json[pos] : '\0';
}

// A JSON array reads as a tree whose children all have empty keys; an object's children have names.
bool is_array_node(const boost::property_tree::ptree &node)
{
    if (!node.data().empty())
        return false;
    for (const auto &child : node)
        if (!child.first.empty())
            return false;
    return true;
}

// The text of a scalar member, or nothing when the member is absent or is an object or array.
std::optional<std::string> member_text(const boost::property_tree::ptree &node, const char *key)
{
    const auto it = node.find(key);
    if (it == node.not_found() || !it->second.empty())
        return std::nullopt;
    return it->second.data();
}

enum class EntryResult
{
    Ok,
    Skipped,
    BadName,
    NotObject
};

// Reads one {"type","name","size","date"} element of a listing.
EntryResult parse_entry(const boost::property_tree::ptree &node, PrintHostDirEntry &entry)
{
    if (node.empty())
    {
        // A scalar is not an entry; an empty object is an entry without a type
        return node.data().empty() ? EntryResult::Skipped : EntryResult::NotObject;
    }
    for (const auto &child : node)
        if (child.first.empty())
            return EntryResult::NotObject;

    const std::optional<std::string> type = member_text(node, "type");
    if (!type || (*type != "d" && *type != "f"))
        return EntryResult::Skipped;
    std::optional<std::string> name = member_text(node, "name");
    if (!name || name->empty())
        return EntryResult::Skipped;
    if (!is_valid_utf8(*name))
        return EntryResult::BadName;

    entry = PrintHostDirEntry();
    entry.name = std::move(*name);
    entry.is_dir = *type == "d";
    if (!entry.is_dir)
    {
        // An absent or unreadable size is 0
        const std::optional<std::string> size = member_text(node, "size");
        std::uint64_t value = 0;
        if (size && parse_uint64(*size, value))
            entry.size = value;
    }
    // An absent or unreadable date leaves modified empty
    if (const std::optional<std::string> date = member_text(node, "date"))
    {
        std::int64_t seconds = 0;
        bool is_utc = false;
        if (parse_iso_time(*date, seconds, is_utc))
        {
            entry.modified = seconds;
            entry.modified_is_utc = is_utc;
        }
    }
    return EntryResult::Ok;
}

// Appends the entries of a JSON array node. False when an element is not an object.
bool parse_entries(const boost::property_tree::ptree &array, std::vector<PrintHostDirEntry> &out, ParseStats &stats)
{
    for (const auto &child : array)
    {
        PrintHostDirEntry entry;
        switch (parse_entry(child.second, entry))
        {
        case EntryResult::Ok:
            out.push_back(std::move(entry));
            break;
        case EntryResult::Skipped:
            ++stats.skipped;
            break;
        case EntryResult::BadName:
            ++stats.bad_names;
            break;
        case EntryResult::NotObject:
            return false;
        }
    }
    return true;
}

} // namespace

std::string encode_path_segments(const std::string &path)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(path.size());
    for (const char ch : path)
    {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '/' || is_unreserved(c))
            out += ch;
        else
        {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}

std::string dsf_encode_path(const std::string &path, bool decoded_twice)
{
    std::string once = encode_path_segments(path);
    if (!decoded_twice)
        return once;
    std::string twice;
    twice.reserve(once.size() + once.size() / 2);
    for (const char ch : once)
    {
        twice += ch;
        if (ch == '%')
            twice += "25";
    }
    return twice;
}

bool dsf_decodes_twice(const std::string &version)
{
    size_t pos = 0;
    if (pos < version.size() && (version[pos] == 'v' || version[pos] == 'V'))
        ++pos;
    int version_major = 0;
    int version_minor = 0;
    if (!read_decimal(version, pos, version_major) || pos >= version.size() || version[pos] != '.')
        return true;
    ++pos;
    if (!read_decimal(version, pos, version_minor))
        return true;
    // The patch and any suffix cannot move a version across 3.7.0
    return version_major < DSF_DECODES_ONCE_MAJOR ||
           (version_major == DSF_DECODES_ONCE_MAJOR && version_minor < DSF_DECODES_ONCE_MINOR);
}

bool normalize_path(const std::string &in, std::string &out)
{
    std::string result;
    size_t pos = 0;
    while (pos <= in.size())
    {
        size_t end = in.find_first_of("/\\", pos);
        if (end == std::string::npos)
            end = in.size();
        const std::string segment = in.substr(pos, end - pos);
        if (segment == "." || segment == "..")
        {
            out.clear();
            return false;
        }
        if (!segment.empty())
        {
            if (!result.empty())
                result += '/';
            result += segment;
        }
        pos = end + 1;
    }
    out = std::move(result);
    return true;
}

bool is_valid_utf8(const std::string &s)
{
    const size_t n = s.size();
    size_t i = 0;
    while (i < n)
    {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80)
        {
            ++i;
            continue;
        }
        size_t trailing = 0;
        unsigned char lo = 0x80, hi = 0xBF; // allowed range of the first trailing byte
        if (c >= 0xC2 && c <= 0xDF)
            trailing = 1;
        else if (c >= 0xE0 && c <= 0xEF)
        {
            trailing = 2;
            if (c == 0xE0)
                lo = 0xA0; // overlong
            else if (c == 0xED)
                hi = 0x9F; // surrogates
        }
        else if (c >= 0xF0 && c <= 0xF4)
        {
            trailing = 3;
            if (c == 0xF0)
                lo = 0x90; // overlong
            else if (c == 0xF4)
                hi = 0x8F; // above U+10FFFF
        }
        else
            return false;
        // Truncated sequence
        if (i + trailing >= n)
            return false;
        const unsigned char first = static_cast<unsigned char>(s[i + 1]);
        if (first < lo || first > hi)
            return false;
        for (size_t k = 2; k <= trailing; ++k)
        {
            const unsigned char t = static_cast<unsigned char>(s[i + k]);
            if (t < 0x80 || t > 0xBF)
                return false;
        }
        i += trailing + 1;
    }
    return true;
}

NameIssue check_folder_name(const std::string &name, const std::string &unusable_symbols)
{
    if (name.find_first_not_of(' ') == std::string::npos)
        return NameIssue::Empty;
    if (!is_valid_utf8(name))
        return NameIssue::BadUtf8;
    if (name.find_first_of("/\\") != std::string::npos)
        return NameIssue::Separator;
    for (const char ch : name)
    {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F)
            return NameIssue::Control;
    }
    if (!unusable_symbols.empty() && name.find_first_of(unusable_symbols) != std::string::npos)
        return NameIssue::Unusable;
    if (name.front() == '.')
        return NameIssue::LeadingDot;
    if (name.back() == ' ' || name.back() == '.')
        return NameIssue::TrailingSpaceOrDot;
    if (name.size() > 255)
        return NameIssue::TooLong;
    return NameIssue::None;
}

NameIssue check_relative_path(const std::string &in, const std::string &unusable_symbols, std::string &normalized)
{
    if (!normalize_path(in, normalized))
        return NameIssue::DotSegment;
    if (normalized.empty())
        return NameIssue::Empty;
    size_t pos = 0;
    while (pos <= normalized.size())
    {
        size_t end = normalized.find('/', pos);
        if (end == std::string::npos)
            end = normalized.size();
        const NameIssue issue = check_folder_name(normalized.substr(pos, end - pos), unusable_symbols);
        if (issue != NameIssue::None)
            return issue;
        pos = end + 1;
    }
    return NameIssue::None;
}

bool path_fits_rrf(const std::string &path)
{
    return RRF_GCODES_PREFIX.size() + path.size() <= RRF_MAX_PATH_BYTES;
}

bool job_file_covers(const std::string &job_path, const std::string &entry_path, bool is_dir, bool ignore_case)
{
    std::string job, entry;
    if (!normalize_path(job_path, job) || !normalize_path(entry_path, entry))
        return true;
    if (job.empty())
        return false;
    // ASCII letters only are folded; every other byte, UTF-8 included, compares exactly
    const bool same = ignore_case ? job.size() == entry.size() && starts_with_ignoring_case(job, entry) : job == entry;
    if (same)
        return true;
    if (!is_dir)
        return false;
    if (entry.empty())
        return true;
    // A folder holds the file when its path and a '/' start the file's path
    const bool prefix = ignore_case ? starts_with_ignoring_case(job, entry) : job.compare(0, entry.size(), entry) == 0;
    return job.size() > entry.size() && prefix && job[entry.size()] == '/';
}

bool path_inside_folder(const std::string &path, const std::string &folder)
{
    std::string inner, outer;
    if (!normalize_path(path, inner) || !normalize_path(folder, outer))
        return false;
    if (inner.empty())
        return false;
    if (outer.empty())
        return true;
    // Inside when the folder's path and a '/' start the path
    return inner.size() > outer.size() && inner.compare(0, outer.size(), outer) == 0 && inner[outer.size()] == '/';
}

std::optional<std::string> strip_gcodes_prefix(const std::string &job_file_name)
{
    for (const std::string_view prefix : {RRF_GCODES_PREFIX, std::string_view("/gcodes/")})
    {
        if (job_file_name.size() > prefix.size() && starts_with_ignoring_case(job_file_name, prefix))
            return job_file_name.substr(prefix.size());
    }
    return std::nullopt;
}

bool parse_iso_time(const std::string &text, std::int64_t &seconds, bool &is_utc)
{
    // YYYY-MM-DDTHH:MM:SS is 19 characters
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (text.size() < 19 || !parse_digits(text, 0, 4, year) || text[4] != '-' || !parse_digits(text, 5, 2, month) ||
        text[7] != '-' || !parse_digits(text, 8, 2, day) || text[10] != 'T' || !parse_digits(text, 11, 2, hour) ||
        text[13] != ':' || !parse_digits(text, 14, 2, minute) || text[16] != ':' || !parse_digits(text, 17, 2, second))
        return false;
    if (month < 1 || month > 12 || day < 1 || day > days_in_month(year, month) || hour > 23 || minute > 59 ||
        second > 59)
        return false;

    size_t pos = 19;
    // An optional fraction of any length, dropped
    if (pos < text.size() && text[pos] == '.')
    {
        const size_t digits_start = ++pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9')
            ++pos;
        if (pos == digits_start)
            return false;
    }

    bool has_zone = false;
    std::int64_t offset = 0;
    if (pos == text.size())
        has_zone = false;
    else if (text[pos] == 'Z' && pos + 1 == text.size())
        has_zone = true;
    else if ((text[pos] == '+' || text[pos] == '-') && pos + 6 == text.size())
    {
        int off_hour = 0, off_minute = 0;
        if (!parse_digits(text, pos + 1, 2, off_hour) || text[pos + 3] != ':' ||
            !parse_digits(text, pos + 4, 2, off_minute) || off_hour > 23 || off_minute > 59)
            return false;
        offset = (text[pos] == '-' ? -1 : 1) * (std::int64_t(off_hour) * 3600 + std::int64_t(off_minute) * 60);
        has_zone = true;
    }
    else
        return false;

    const std::int64_t local = days_from_civil(year, month, day) * 86400 + std::int64_t(hour) * 3600 +
                               std::int64_t(minute) * 60 + second;
    seconds = local - offset;
    is_utc = has_zone;
    return true;
}

bool parse_dsf_directory(const std::string &json, std::vector<PrintHostDirEntry> &out, ParseStats &stats,
                         std::string &reason)
{
    out.clear();
    stats = ParseStats();
    if (first_significant(json) != '[')
    {
        reason = MALFORMED_REPLY;
        return false;
    }
    try
    {
        boost::property_tree::ptree tree;
        read_json_bounded(json, tree);
        if (!is_array_node(tree) || !parse_entries(tree, out, stats))
        {
            out.clear();
            stats = ParseStats();
            reason = MALFORMED_REPLY;
            return false;
        }
    }
    catch (const boost::property_tree::ptree_error &)
    {
        out.clear();
        stats = ParseStats();
        reason = MALFORMED_REPLY;
        return false;
    }
    return true;
}

bool parse_rrf_filelist_page(const std::string &json, RrfPage &out, std::string &reason)
{
    out = RrfPage();
    const auto malformed = [&]()
    {
        out = RrfPage();
        reason = MALFORMED_REPLY;
        return false;
    };
    if (first_significant(json) != '{')
        return malformed();
    try
    {
        boost::property_tree::ptree tree;
        read_json_bounded(json, tree);

        // err absent is 0; present, it must be an integer
        const auto err_it = tree.find("err");
        if (err_it != tree.not_found())
        {
            if (!err_it->second.empty() || !parse_int(err_it->second.data(), out.err))
                return malformed();
        }
        // next absent stays empty; present, it must be an integer
        const auto next_it = tree.find("next");
        if (next_it != tree.not_found())
        {
            int next = 0;
            if (!next_it->second.empty() || !parse_int(next_it->second.data(), next))
                return malformed();
            out.next = next;
        }
        const auto files_it = tree.find("files");
        if (files_it == tree.not_found())
        {
            // A successful reply always carries files
            if (out.err == 0)
                return malformed();
        }
        else if (!is_array_node(files_it->second) || !parse_entries(files_it->second, out.entries, out.stats))
            return malformed();
    }
    catch (const boost::property_tree::ptree_error &)
    {
        return malformed();
    }
    return true;
}

PageStep next_rrf_step(const RrfPage &page, int first, int &next_first)
{
    if (page.err == 2)
        return PageStep::NotFound;
    if (page.err == 1)
        return PageStep::Unmounted;
    if (page.err != 0)
        return PageStep::Error;
    if (!page.next || *page.next < 0)
        return PageStep::Malformed;
    if (*page.next == 0)
        return PageStep::Done;
    if (*page.next > first)
    {
        next_first = *page.next;
        return PageStep::Continue;
    }
    return PageStep::Stall;
}

int rrf_503_wait_ms(int retry)
{
    constexpr int FIRST_WAIT_MS = 250;
    constexpr int MAX_WAIT_MS = 2000;
    int ms = FIRST_WAIT_MS;
    for (int i = 1; i < retry && ms < MAX_WAIT_MS; ++i)
        ms *= 2;
    return ms < MAX_WAIT_MS ? ms : MAX_WAIT_MS;
}

std::string rrf_503_exhausted_reason(int retries)
{
    return "HTTP 503 after " + std::to_string(retries) + (retries == 1 ? " retry" : " retries");
}

RrfListResult list_rrf(const std::function<HostReply(int first)> &fetch, const std::function<bool()> &reconnect,
                       const std::function<void(int retry)> &wait_before_retry, const std::atomic<bool> *cancel,
                       int max_pages, std::size_t max_entries, int max_503_retries)
{
    RrfListResult result;
    // Every status other than Ok discards the entries gathered so far
    const auto fail = [&result](RrfListStatus status, std::string reason)
    {
        result.status = status;
        result.reason = std::move(reason);
        result.entries.clear();
        return result;
    };

    int first = 0;
    bool reconnected = false;
    for (;;)
    {
        if (cancel != nullptr && cancel->load())
            return fail(RrfListStatus::Cancelled, "cancelled");

        const HostReply reply = fetch(first);
        if (reply.status == 401)
        {
            // One reconnect per listing, then the same page again
            if (reconnected)
                return fail(RrfListStatus::Unauthorized, "HTTP 401 after reconnecting");
            reconnected = true;
            ++result.reconnects;
            if (!reconnect())
                return fail(RrfListStatus::Unauthorized, "HTTP 401 and the reconnect failed");
            continue;
        }
        if (reply.status == 503)
        {
            // Up to max_503_retries waits per listing, each followed by the same page again
            if (result.retries_503 >= max_503_retries)
                return fail(RrfListStatus::Busy, rrf_503_exhausted_reason(max_503_retries));
            ++result.retries_503;
            wait_before_retry(result.retries_503);
            continue;
        }
        if (reply.status == 0)
            return fail(RrfListStatus::HttpError,
                        reply.transport_error.empty() ? std::string("no reply") : reply.transport_error);
        if (reply.status != 200)
            return fail(RrfListStatus::HttpError, "HTTP " + std::to_string(reply.status));

        RrfPage page;
        std::string reason;
        if (!parse_rrf_filelist_page(reply.body, page, reason))
            return fail(RrfListStatus::Malformed, reason);
        ++result.pages;
        result.stats.skipped += page.stats.skipped;
        result.stats.bad_names += page.stats.bad_names;

        int next_first = first;
        const PageStep step = next_rrf_step(page, first, next_first);
        switch (step)
        {
        case PageStep::NotFound:
            return fail(RrfListStatus::NotFound, "folder not found (err 2)");
        case PageStep::Unmounted:
            return fail(RrfListStatus::Unmounted, "volume not mounted (err 1)");
        case PageStep::Error:
            return fail(RrfListStatus::Malformed, "unexpected err " + std::to_string(page.err));
        case PageStep::Malformed:
            return fail(RrfListStatus::Malformed, "page without a valid next");
        case PageStep::Stall:
            return fail(RrfListStatus::Stalled, "next did not advance past " + std::to_string(first));
        case PageStep::Continue:
        case PageStep::Done:
            break;
        }

        result.entries.insert(result.entries.end(), std::make_move_iterator(page.entries.begin()),
                              std::make_move_iterator(page.entries.end()));
        if (result.entries.size() > max_entries)
            return fail(RrfListStatus::PageCap, "folder too large to list");
        if (step == PageStep::Done)
        {
            result.status = RrfListStatus::Ok;
            return result;
        }
        if (result.pages >= max_pages)
            return fail(RrfListStatus::PageCap, "folder too large to list");
        first = next_first;
    }
}

void peek_queue_push_front(std::deque<std::string> &queue, const std::vector<std::string> &paths)
{
    std::unordered_set<std::string> seen;
    std::deque<std::string> result;
    for (const std::string &path : paths)
        if (seen.insert(path).second)
            result.push_back(path);
    for (std::string &path : queue)
        if (seen.insert(path).second)
            result.push_back(std::move(path));
    queue = std::move(result);
}

bool peek_queue_promote(std::deque<std::string> &queue, const std::string &path)
{
    const auto it = std::find(queue.begin(), queue.end(), path);
    if (it == queue.end())
        return false;
    if (it != queue.begin())
    {
        std::string moved = std::move(*it);
        queue.erase(it);
        queue.push_front(std::move(moved));
    }
    return true;
}

bool peek_queue_remove(std::deque<std::string> &queue, const std::string &path)
{
    const auto it = std::find(queue.begin(), queue.end(), path);
    if (it == queue.end())
        return false;
    queue.erase(it);
    return true;
}

} // namespace PrintHostIO
} // namespace Luminary
