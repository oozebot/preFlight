///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "luminary/io/printhost/PrintHostDirEntry.hpp"

namespace Luminary
{

// Folder listing for Duet hosts: the reply parsers of both transports (the DSF machine/directory
// array and the standalone rr_filelist pages), the rr_filelist paging loop, path and name checks,
// the path encoders, the DSF version rule, the printing-file path rules and the upload dialog's peek
// queue order. Pure functions: no network, no counters. Every reason they write is English for the
// log.
namespace PrintHostIO
{

// Percent-encodes every byte of every segment except the RFC 3986 unreserved set
// (A-Z a-z 0-9 - _ . ~), with uppercase hex; a '/' between segments is kept as is.
std::string encode_path_segments(const std::string &path);

// The path of a DSF request: encode_path_segments, then, for a server that decodes the path twice,
// every '%' of the result encoded again as "%25", so the second decoding yields the name.
std::string dsf_encode_path(const std::string &path, bool decoded_twice);

// Whether a DSF of this version decodes a request path twice: every version below 3.7.0. Reads
// major.minor after an optional 'v'; whatever follows (the patch, a prerelease or build suffix) is
// ignored, so 3.7.0-rc.2 is 3.7. An empty or unreadable version is read as decoding twice.
bool dsf_decodes_twice(const std::string &version);

// Converts backslashes to '/', collapses repeated slashes and strips leading and trailing slashes.
// Returns false with out cleared when any segment is "." or "..". An empty or all-slash input is
// the root: true with out empty.
bool normalize_path(const std::string &in, std::string &out);

// Strict UTF-8: no overlong forms, no encoded surrogates, nothing above U+10FFFF.
bool is_valid_utf8(const std::string &s);

enum class NameIssue
{
    None,
    Empty,              // nothing left after trimming spaces
    Separator,          // contains '/' or '\'
    Unusable,           // contains a byte of the host's unusable symbols
    Control,            // contains a byte 0x00 to 0x1F or 0x7F
    LeadingDot,         // the host does not list names starting with '.'
    TrailingSpaceOrDot, // the host's file system strips them, so the name would change
    TooLong,            // more than 255 UTF-8 bytes
    BadUtf8,            // not valid UTF-8
    DotSegment          // a path segment is "." or ".."
};

// Checks one folder or file name. When a name has several issues the first of this order is
// returned: Empty, BadUtf8, Separator, Control, Unusable, LeadingDot, TrailingSpaceOrDot, TooLong.
NameIssue check_folder_name(const std::string &name, const std::string &unusable_symbols);

// Normalises a relative path (a rejected path is DotSegment, with normalized cleared), then checks
// every segment with check_folder_name. The root has no file name and is Empty. normalized holds the
// normalised path whenever normalize_path accepted it.
NameIssue check_relative_path(const std::string &in, const std::string &unusable_symbols, std::string &normalized);

// Whether "0:/gcodes/<path>" fits RepRapFirmware's 120-byte path buffer, counted in UTF-8 bytes. The
// firmware truncates a longer name, so a request with it would address another entry.
bool path_fits_rrf(const std::string &path);

// Whether deleting the entry at entry_path removes the file at job_path: the same path, or entry_path
// is a folder that holds it at any depth. Both are normalised, then compared segment by segment, so
// "a/b" does not hold "a/bc/x". With ignore_case the ASCII letters A-Z and a-z compare equal, for a
// host whose file system ignores case (FAT); any other byte, UTF-8 included, always compares exactly.
// An empty job_path is no file and is covered by nothing; the root folder covers every file. A path
// that normalize_path refuses cannot be compared and is reported as covered.
bool job_file_covers(const std::string &job_path, const std::string &entry_path, bool is_dir, bool ignore_case);

// Whether the entry at path lies inside the folder at any depth. Both are normalised, then compared
// segment by segment with exact case, so "a/b" does not hold "a/bc/x" and a folder is not inside
// itself. The root folder holds every entry; the root itself and an empty path are inside nothing. A
// path that normalize_path refuses is inside nothing.
bool path_inside_folder(const std::string &path, const std::string &folder);

// The printing file's path below the upload root, from the firmware's name for it: "0:/gcodes/x" and
// "/gcodes/x", the prefix compared without regard to ASCII case, give "x" as sent. Any other name,
// one with nothing after the prefix included, is not below the upload root and gives nothing.
std::optional<std::string> strip_gcodes_prefix(const std::string &job_file_name);

// Parses YYYY-MM-DDTHH:MM:SS with an optional fraction of any length (dropped) and an optional zone
// 'Z', +HH:MM or -HH:MM. With a zone the result is UTC and is_utc is true; without one it is the
// wall-clock time read as UTC and is_utc is false. Anything else returns false and leaves the
// outputs unchanged.
bool parse_iso_time(const std::string &text, std::int64_t &seconds, bool &is_utc);

struct ParseStats
{
    int skipped = 0;   // entries with an unknown type or a missing or empty name, dropped
    int bad_names = 0; // entries whose name is not valid UTF-8, dropped
};

// Parses the DSF machine/directory reply, a flat JSON array of {"type":"d"|"f","name","size","date"}.
// out and stats are reset on entry. A folder's size is 0; a file without a size is 0; an absent or
// unparsable date leaves modified empty. Returns false with reason "malformed reply" when the text
// is not a JSON array of objects.
bool parse_dsf_directory(const std::string &json, std::vector<PrintHostDirEntry> &out, ParseStats &stats,
                         std::string &reason);

// One rr_filelist reply.
struct RrfPage
{
    std::vector<PrintHostDirEntry> entries;
    std::optional<int> next; // empty when the reply has no next
    int err = 0;             // 0 when the reply has no err
    ParseStats stats;
};

// Parses one rr_filelist reply. out is reset on entry. Returns false with reason "malformed reply"
// when the text is not a JSON object, when err or next is not an integer, when files is not an
// array, or when err is 0 and files is missing.
bool parse_rrf_filelist_page(const std::string &json, RrfPage &out, std::string &reason);

enum class PageStep
{
    Continue,  // fetch the next page from next_first
    Done,      // next is 0, the listing is complete
    Stall,     // 0 < next <= first, the listing would not advance
    NotFound,  // err 2
    Unmounted, // err 1
    Error,     // any other non-zero err
    Malformed  // err 0 with a missing or negative next
};

// Decides how a listing goes on after a page requested from first. next_first is written only on
// Continue.
PageStep next_rrf_step(const RrfPage &page, int first, int &next_first);

struct HostReply
{
    long status = 0; // HTTP status; 0 when no reply arrived
    std::string body;
    std::string transport_error; // curl's message when status is 0
};

enum class RrfListStatus
{
    Ok,
    NotFound,
    Unmounted,
    Malformed,
    Stalled,
    PageCap,
    Unauthorized,
    Busy,
    HttpError,
    Cancelled
};

struct RrfListResult
{
    RrfListStatus status = RrfListStatus::HttpError;
    std::vector<PrintHostDirEntry> entries; // empty unless status is Ok
    std::string reason;
    int pages = 0;       // pages that arrived with status 200 and parsed
    int reconnects = 0;  // calls to reconnect()
    int retries_503 = 0; // calls to wait_before_retry()
    ParseStats stats;    // summed over the parsed pages
};

constexpr int RRF_MAX_PAGES = 100;
constexpr std::size_t RRF_MAX_ENTRIES = 5000;

// The standalone firmware answers 503 while it is short of output buffers, which a browser polling it
// at the same time is enough to cause: a listing, and each other standalone browse request, repeats a
// 503 up to this many times before it fails.
constexpr int RRF_MAX_503_RETRIES = 5;

// The wait in milliseconds before 503 retry number retry (1 for the first): 250, doubled for each
// further retry, at most 2000 (250, 500, 1000, 2000, 2000).
int rrf_503_wait_ms(int retry);

// The reason of a call whose 503 retries ran out: "HTTP 503 after <retries> retries".
std::string rrf_503_exhausted_reason(int retries);

// Lists one folder through rr_filelist pages, starting at first 0. cancel (may be null) is checked
// before every fetch. A 401 calls reconnect() once per listing and repeats the page. A 503 calls
// wait_before_retry(n) with n = 1, 2, ... and repeats the page, up to max_503_retries times per
// listing; the next 503 is Busy with rrf_503_exhausted_reason as the reason. Any status other than Ok
// clears entries. An err other than 0, 1 or 2 is Malformed.
RrfListResult list_rrf(const std::function<HostReply(int first)> &fetch, const std::function<bool()> &reconnect,
                       const std::function<void(int retry)> &wait_before_retry, const std::atomic<bool> *cancel,
                       int max_pages = RRF_MAX_PAGES, std::size_t max_entries = RRF_MAX_ENTRIES,
                       int max_503_retries = RRF_MAX_503_RETRIES);

// The upload dialog's background peek queue: folder paths waiting for a one-level listing, the next one first, each
// path at most once.

// Puts paths ahead of every queued path, in their order. A path already queued moves there, and a path given twice
// keeps its first place, so the queue holds each path once.
void peek_queue_push_front(std::deque<std::string> &queue, const std::vector<std::string> &paths);

// Moves path to the front and returns true when it is queued; otherwise the queue is left as it is and false is
// returned.
bool peek_queue_promote(std::deque<std::string> &queue, const std::string &path);

// Removes path from the queue; false when it was not queued.
bool peek_queue_remove(std::deque<std::string> &queue, const std::string &path);

} // namespace PrintHostIO
} // namespace Luminary
