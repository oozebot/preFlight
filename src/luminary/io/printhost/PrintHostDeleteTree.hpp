///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "luminary/io/printhost/PrintHostDirEntry.hpp"

namespace Luminary
{

// Deleting a folder and everything in it on a print host that removes one file or one empty folder
// per request. The walk is host-neutral: the host supplies the listing, the delete and its checks as
// callbacks. No network, no counters; every reason the walk writes itself is English for the log.
namespace PrintHostIO
{

// The result of one listing or one delete.
enum class EntryResult
{
    Ok,
    NotFound, // the folder or entry is not on the host
    Failed    // the callback's reason says why
};

struct DeleteTreeSummary
{
    std::size_t files_deleted = 0;
    std::size_t folders_deleted = 0;
    std::size_t already_gone = 0; // entries and folders that were gone when the walk reached them
    // The entry the walk stopped at: set on a failure, and on a cancel after at least one deletion.
    std::string stopped_at;
    bool stopped_at_is_dir = false;
    bool cancelled = false;
    // A callback's reason, "cancelled", or one of the walk's own: "root", "path", "name", "depth",
    // "entries".
    std::string reason;
};

enum class DeleteTreeOutcome
{
    Ok,
    Failed,
    Cancelled
};

// Lists one folder into entries.
using ListFn =
    std::function<EntryResult(const std::string &dir, std::vector<PrintHostDirEntry> &entries, std::string &reason)>;
// Deletes one file, or one folder that holds nothing.
using DeleteFn = std::function<EntryResult(const std::string &path, bool is_dir, std::string &reason)>;
// Called before each folder's listing; false stops the walk with reason.
using CheckFn = std::function<bool(const std::string &dir, std::string &reason)>;
// Called before each listing and each delete with the number of entries deleted so far; false cancels.
using ProgressFn = std::function<bool(const std::string &path, std::size_t done)>;

constexpr std::size_t DELETE_TREE_MAX_DEPTH = 64;
constexpr std::size_t DELETE_TREE_MAX_ENTRIES = 2000;

// Deletes dir and everything in it, bottom-up: check(dir), the listing of dir, its files in listing
// order, each subfolder the same way in listing order, then dir itself.
// - dir is relative to the upload root and normalised (normalize_path leaves it unchanged). The root
//   (reason "root") and any other path (reason "path") are Failed before any callback runs.
// - A listed name that is empty, "." or "..", or holds a slash or a backslash, fails its folder with
//   reason "name" before any entry of that listing is deleted.
// - NotFound from a delete counts in already_gone and the walk goes on. NotFound from a listing counts
//   that folder in already_gone and skips it; for dir itself the outcome is Ok with nothing deleted.
// - cancel (may be null) is read before every callback; progress answering false is a cancel.
// - A folder nested more than max_depth below dir is Failed before any callback for it (reason
//   "depth"); listings that hold more than max_entries entries in all fail the folder whose listing
//   passed the cap (reason "entries").
// - The first failure stops the walk.
// summary is reset on entry and updated as the walk goes, so an exception thrown by a callback leaves
// it holding what was deleted. check and progress may be empty; list and del may not.
DeleteTreeOutcome delete_tree(const std::string &dir, const ListFn &list, const DeleteFn &del, const CheckFn &check,
                              const std::atomic<bool> *cancel, const ProgressFn &progress, DeleteTreeSummary &summary,
                              std::size_t max_depth = DELETE_TREE_MAX_DEPTH,
                              std::size_t max_entries = DELETE_TREE_MAX_ENTRIES);

} // namespace PrintHostIO
} // namespace Luminary
