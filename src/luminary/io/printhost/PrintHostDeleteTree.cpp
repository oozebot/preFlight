///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "PrintHostDeleteTree.hpp"

#include <utility>

#include "luminary/io/printhost/DuetFileList.hpp"

namespace Luminary
{
namespace PrintHostIO
{

namespace
{

// A listed name that would not name one entry of its folder once joined to the folder's path.
bool is_unsafe_name(const std::string &name)
{
    return name.empty() || name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos;
}

// One walk of delete_tree. Every step that stops the walk records why in the summary and returns
// false, so a caller returns it unchanged.
class TreeWalk
{
public:
    TreeWalk(const ListFn &list, const DeleteFn &del, const CheckFn &check, const std::atomic<bool> *cancel,
             const ProgressFn &progress, DeleteTreeSummary &summary, std::size_t max_depth, std::size_t max_entries)
        : m_list(list)
        , m_del(del)
        , m_check(check)
        , m_cancel(cancel)
        , m_progress(progress)
        , m_summary(summary)
        , m_max_depth(max_depth)
        , m_max_entries(max_entries)
    {
    }

    DeleteTreeOutcome outcome() const { return m_outcome; }

    // Deletes the folder at dir, depth levels below the walk's dir, after everything in it.
    bool folder(const std::string &dir, std::size_t depth)
    {
        if (depth > m_max_depth)
            return failed(dir, true, "depth");
        if (cancel_requested())
            return cancelled(dir, true);
        if (m_check)
        {
            std::string reason;
            if (!m_check(dir, reason))
                return failed(dir, true, std::move(reason));
        }
        if (!report(dir, true))
            return false;

        std::vector<PrintHostDirEntry> entries;
        std::string reason;
        const EntryResult listed = m_list(dir, entries, reason);
        if (listed == EntryResult::NotFound)
        {
            // Removed by another client, contents and all
            ++m_summary.already_gone;
            return true;
        }
        if (listed != EntryResult::Ok)
            return failed(dir, true, std::move(reason));

        m_listed += entries.size();
        if (m_listed > m_max_entries)
            return failed(dir, true, "entries");
        // Every name is checked before the first delete, so a listing that holds one name that would
        // address another entry deletes nothing in this folder.
        for (const PrintHostDirEntry &entry : entries)
            if (is_unsafe_name(entry.name))
                return failed(dir, true, "name");

        for (const PrintHostDirEntry &entry : entries)
            if (!entry.is_dir && !remove(dir + "/" + entry.name, false))
                return false;
        for (const PrintHostDirEntry &entry : entries)
            if (entry.is_dir && !folder(dir + "/" + entry.name, depth + 1))
                return false;
        return remove(dir, true);
    }

private:
    std::size_t deleted() const { return m_summary.files_deleted + m_summary.folders_deleted; }

    bool cancel_requested() const { return m_cancel != nullptr && m_cancel->load(); }

    bool failed(const std::string &path, bool is_dir, std::string reason)
    {
        m_outcome = DeleteTreeOutcome::Failed;
        m_summary.stopped_at = path;
        m_summary.stopped_at_is_dir = is_dir;
        m_summary.reason = std::move(reason);
        return false;
    }

    // path is the entry whose call was not made.
    bool cancelled(const std::string &path, bool is_dir)
    {
        m_outcome = DeleteTreeOutcome::Cancelled;
        m_summary.cancelled = true;
        m_summary.reason = "cancelled";
        // The place of a cancel is reported only once something is gone
        if (deleted() > 0)
        {
            m_summary.stopped_at = path;
            m_summary.stopped_at_is_dir = is_dir;
        }
        return false;
    }

    // Reports the call on path to progress; false when the walk is cancelled before that call.
    bool report(const std::string &path, bool is_dir)
    {
        if (cancel_requested())
            return cancelled(path, is_dir);
        if (m_progress && !m_progress(path, deleted()))
            return cancelled(path, is_dir);
        // progress may have set the flag
        if (cancel_requested())
            return cancelled(path, is_dir);
        return true;
    }

    bool remove(const std::string &path, bool is_dir)
    {
        if (!report(path, is_dir))
            return false;
        std::string reason;
        const EntryResult result = m_del(path, is_dir, reason);
        if (result == EntryResult::NotFound)
        {
            ++m_summary.already_gone;
            return true;
        }
        if (result != EntryResult::Ok)
            return failed(path, is_dir, std::move(reason));
        if (is_dir)
            ++m_summary.folders_deleted;
        else
            ++m_summary.files_deleted;
        return true;
    }

    const ListFn &m_list;
    const DeleteFn &m_del;
    const CheckFn &m_check;
    const std::atomic<bool> *m_cancel;
    const ProgressFn &m_progress;
    DeleteTreeSummary &m_summary;
    const std::size_t m_max_depth;
    const std::size_t m_max_entries;
    std::size_t m_listed = 0; // entries of every listing so far
    DeleteTreeOutcome m_outcome = DeleteTreeOutcome::Ok;
};

} // namespace

DeleteTreeOutcome delete_tree(const std::string &dir, const ListFn &list, const DeleteFn &del, const CheckFn &check,
                              const std::atomic<bool> *cancel, const ProgressFn &progress, DeleteTreeSummary &summary,
                              std::size_t max_depth, std::size_t max_entries)
{
    summary = DeleteTreeSummary();

    // Only a normalised path below the root is walked: anything else could name another folder.
    std::string normalized;
    const bool readable = normalize_path(dir, normalized);
    if (readable && normalized.empty())
    {
        summary.stopped_at_is_dir = true;
        summary.reason = "root";
        return DeleteTreeOutcome::Failed;
    }
    if (!readable || normalized != dir)
    {
        summary.stopped_at = dir;
        summary.stopped_at_is_dir = true;
        summary.reason = "path";
        return DeleteTreeOutcome::Failed;
    }

    TreeWalk walk(list, del, check, cancel, progress, summary, max_depth, max_entries);
    walk.folder(dir, 0);
    return walk.outcome();
}

} // namespace PrintHostIO
} // namespace Luminary
