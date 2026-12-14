///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) 2023 Pedro Lamas @PedroLamas
///|/ Copyright (c) Prusa Research 2018 - 2023 David Kocík @kocikdav, Lukáš Matěna @lukasmatena, Vojtěch Bubník @bubnikv, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2020 Sergey Kovalev @RandoMan70
///|/ Copyright (c) 2019 Spencer Owen @spuder
///|/ Copyright (c) 2019 Stephan Reichhelm @stephanr
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "PrintHost.hpp"

#include <vector>
#include <algorithm>
#include <cstdlib>
#include <thread>
#include <exception>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <boost/log/trivial.hpp>
#include <boost/filesystem.hpp>

#include <wx/string.h>
#include <wx/app.h>
#include <wx/arrstr.h>

#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/io/printhost/DuetFileList.hpp"
#include "luminary/io/printhost/PrintHostDeleteTree.hpp"
#include "luminary/platform/concurrency/Thread.hpp"
#include "DSKY/GUI/I18N.hpp"
#include "OctoPrint.hpp"
#include "Duet.hpp"
#include "FlashAir.hpp"
#include "AstroBox.hpp"
#include "Repetier.hpp"
#include "MKS.hpp"
#include "Moonraker.hpp"

#include "../GUI/PrintHostDialogs.hpp"

namespace fs = boost::filesystem;
using DSKY::PrintHostQueueDialog;

namespace Luminary
{

PrintHost::~PrintHost() {}

PrintHost *PrintHost::get_print_host(DynamicPrintConfig *config)
{
    PrinterTechnology tech = ptFFF;

    {
        const auto opt = config->option<ConfigOptionEnum<PrinterTechnology>>("printer_technology");
        if (opt != nullptr)
        {
            tech = opt->value;
        }
    }

    if (tech == ptFFF)
    {
        const auto opt = config->option<ConfigOptionEnum<PrintHostType>>("host_type");
        const auto host_type = opt != nullptr ? opt->value : htOctoPrint;

        switch (host_type)
        {
        case htOctoPrint:
            return new OctoPrint(config);
        case htRapid:
            return new Duet(config); // oozeBot Rapid uses Duet protocol
        case htDuet:
            return new Duet(config);
        case htFlashAir:
            return new FlashAir(config);
        case htAstroBox:
            return new AstroBox(config);
        case htRepetier:
            return new Repetier(config);
        case htPrusaLink:
            return new PrusaLink(config);
        case htMKS:
            return new MKS(config);
        case htMoonraker:
            return new Moonraker(config);
        default:
            return nullptr;
        }
    }
    else
    {
        // No print host exists for any other printer technology.
        return nullptr;
    }
}

wxString PrintHost::format_error(const std::string &body, const std::string &error, unsigned status) const
{
    if (status != 0)
    {
        auto wxbody = wxString::FromUTF8(body.data());
        return wxString::Format("HTTP %u: %s", status, wxbody);
    }
    else
    {
        return wxString::FromUTF8(error.data());
    }
}

namespace
{
// A host's error text on one line, for the walk's English reason in the log.
std::string reason_text(const char *what, const wxString &error)
{
    std::string text(error.ToUTF8().data());
    std::replace(text.begin(), text.end(), '\n', ' ');
    return text.empty() ? std::string(what) : std::string(what) + ": " + text;
}

std::size_t delete_tree_entry_cap()
{
#ifdef PREFLIGHT_TEST_HOOKS
    // The test hooks' PREFLIGHT_PRINTHOST_DELETE_CAP=<n> lowers the walk's entry cap to n; read once.
    static const std::size_t cap = []()
    {
        const char *value = std::getenv("PREFLIGHT_PRINTHOST_DELETE_CAP");
        if (value == nullptr || *value == '\0')
            return PrintHostIO::DELETE_TREE_MAX_ENTRIES;
        char *end = nullptr;
        const unsigned long long n = std::strtoull(value, &end, 10);
        if (end == value || *end != '\0' || n >= PrintHostIO::DELETE_TREE_MAX_ENTRIES)
            return PrintHostIO::DELETE_TREE_MAX_ENTRIES;
        return static_cast<std::size_t>(n);
    }();
    return cap;
#else
    return PrintHostIO::DELETE_TREE_MAX_ENTRIES;
#endif
}

// Ends the walk's browse session on every path out of it.
class BrowseSessionGuard
{
public:
    explicit BrowseSessionGuard(const PrintHost &host) : m_host(host) { m_host.begin_browse_session(); }
    ~BrowseSessionGuard()
    {
        try
        {
            m_host.end_browse_session();
        }
        catch (...)
        {
            BOOST_LOG_TRIVIAL(error) << "Print host delete: ending the browse session threw";
        }
    }
    BrowseSessionGuard(const BrowseSessionGuard &) = delete;
    BrowseSessionGuard &operator=(const BrowseSessionGuard &) = delete;

private:
    const PrintHost &m_host;
};
} // namespace

PrintHostBrowseResult print_host_delete_tree(const PrintHost &host, const std::string &storage, const std::string &dir,
                                             wxString &error, const std::atomic<bool> *cancel,
                                             const std::function<bool(const std::string &, size_t)> &progress,
                                             Luminary::PrintHostIO::DeleteTreeSummary &summary)
{
    using Luminary::PrintHostIO::DeleteTreeOutcome;
    using Luminary::PrintHostIO::EntryResult;
    summary = Luminary::PrintHostIO::DeleteTreeSummary();
    error.clear();

    // The root and a path that is not normalised are refused before any request.
    std::string normalized;
    const bool readable = Luminary::PrintHostIO::normalize_path(dir, normalized);
    const bool root = readable && normalized.empty();
    if (!readable || root || normalized != dir)
    {
        BOOST_LOG_TRIVIAL(warning) << "Print host delete refused: "
                                   << (root ? "the top folder" : "the path is not valid");
        DBG_COUNT_LOAD("PRINTHOST_DELETE_REFUSED");
        summary.stopped_at_is_dir = true;
        summary.reason = root ? "root" : "path";
        error = root ? _L("The top folder cannot be deleted") : _L("The folder path is not valid");
        return PrintHostBrowseResult::Failed;
    }

    // The error of the host call that stopped the walk, shown as it is.
    wxString stop_error;
    // The call in progress, for a stop by an exception, which the walk cannot place.
    std::string current_path;
    bool current_is_dir = true;
    // Set when the folder itself was gone before the walk listed it.
    bool dir_gone = false;

    const auto to_entry_result =
        [&stop_error](PrintHostBrowseResult result, const wxString &call_error, const char *what, std::string &reason)
    {
        switch (result)
        {
        case PrintHostBrowseResult::Ok:
            return EntryResult::Ok;
        case PrintHostBrowseResult::NotFound:
            return EntryResult::NotFound;
        case PrintHostBrowseResult::Unsupported:
            stop_error = _L("The printer's reply could not be handled");
            reason = std::string(what) + ": not supported by this host";
            return EntryResult::Failed;
        case PrintHostBrowseResult::Failed:
        default:
            stop_error = call_error;
            reason = reason_text(what, call_error);
            return EntryResult::Failed;
        }
    };

    const Luminary::PrintHostIO::ListFn list =
        [&](const std::string &path, std::vector<PrintHostDirEntry> &entries, std::string &reason)
    {
        current_path = path;
        current_is_dir = true;
        wxString call_error;
        const PrintHostBrowseResult result = host.list_directory(storage, path, entries, call_error, cancel);
        if (result == PrintHostBrowseResult::NotFound && path == dir)
            dir_gone = true;
        return to_entry_result(result, call_error, "listing", reason);
    };
    const Luminary::PrintHostIO::DeleteFn del = [&](const std::string &path, bool is_dir, std::string &reason)
    {
        current_path = path;
        current_is_dir = is_dir;
        wxString call_error;
        const PrintHostBrowseResult result = host.delete_entry(storage, path, is_dir, call_error, cancel);
        return to_entry_result(result, call_error, "delete", reason);
    };
    // Before each folder's listing: the printer must not be printing a file inside it.
    const Luminary::PrintHostIO::CheckFn check = [&](const std::string &path, std::string &reason)
    {
        current_path = path;
        current_is_dir = true;
        std::string job;
        wxString call_error;
        const PrintHostBrowseResult result = host.job_file(storage, job, call_error, cancel);
        // A host that cannot tell what it prints counts as idle.
        if (result == PrintHostBrowseResult::Unsupported)
            return true;
        if (result != PrintHostBrowseResult::Ok)
        {
            // The host counted the unreadable answer; the walk stops on it.
            stop_error = call_error;
            reason = reason_text("printed file", call_error);
            return false;
        }
        if (!job.empty() && Luminary::PrintHostIO::job_file_covers(job, path, true, host.names_ignore_case()))
        {
            BOOST_LOG_TRIVIAL(warning) << "Print host delete refused: the folder holds the file the printer is printing";
            DBG_COUNT_LOAD("PRINTHOST_DELETE_REFUSED");
            stop_error = _L("The folder holds the file the printer is printing");
            reason = "the folder holds the printed file";
            return false;
        }
        return true;
    };
    const Luminary::PrintHostIO::ProgressFn report = [&progress](const std::string &path, std::size_t done)
    {
        return !progress || progress(path, done);
    };

    const std::size_t entry_cap = delete_tree_entry_cap();
    DeleteTreeOutcome outcome = DeleteTreeOutcome::Failed;
    bool threw = false;
    try
    {
        // The session ends when the walk returns or throws, before a handler below runs.
        BrowseSessionGuard session(host);
        outcome = Luminary::PrintHostIO::delete_tree(dir, list, del, check, cancel, report, summary,
                                                     Luminary::PrintHostIO::DELETE_TREE_MAX_DEPTH, entry_cap);
    }
    catch (const std::exception &ex)
    {
        threw = true;
        DBG_COUNT_LOAD("PRINTHOST_HOOK_EXCEPTION");
        BOOST_LOG_TRIVIAL(error) << "Print host delete: a host call threw: " << ex.what();
        wxString detail = wxString::FromUTF8(ex.what());
        if (detail.empty())
            detail = wxString(ex.what());
        stop_error = _L("The printer's reply could not be handled") + "\n" + detail;
        summary.reason = ex.what();
    }
    catch (...)
    {
        threw = true;
        DBG_COUNT_LOAD("PRINTHOST_HOOK_EXCEPTION");
        BOOST_LOG_TRIVIAL(error) << "Print host delete: a host call threw an unknown exception";
        stop_error = _L("The printer's reply could not be handled") + "\nunknown exception";
        summary.reason = "unknown exception";
    }
    if (threw)
    {
        outcome = DeleteTreeOutcome::Failed;
        // The walk counted what it deleted but could not place the stop.
        if (summary.stopped_at.empty() && !current_path.empty())
        {
            summary.stopped_at = current_path;
            summary.stopped_at_is_dir = current_is_dir;
        }
    }

    const std::size_t deleted = summary.files_deleted + summary.folders_deleted;
    if (outcome == DeleteTreeOutcome::Ok)
    {
        if (dir_gone && deleted == 0)
        {
            error = _L("The entry was already gone from the printer");
            return PrintHostBrowseResult::NotFound;
        }
        return PrintHostBrowseResult::Ok;
    }

    if (deleted > 0)
        DBG_COUNT_LOAD("PRINTHOST_DELETE_TREE_PARTIAL");
    // A host call that saw the cancel itself returns Failed; the walk was cancelled all the same.
    if (outcome == DeleteTreeOutcome::Cancelled || (!threw && cancel != nullptr && cancel->load()))
    {
        summary.cancelled = true;
        BOOST_LOG_TRIVIAL(info) << "Print host delete cancelled after " << deleted << " deletions";
        error = _L("The request was cancelled");
        return PrintHostBrowseResult::Failed;
    }
    if (summary.reason == "depth" || summary.reason == "entries")
    {
        DBG_COUNT_LOAD("PRINTHOST_DELETE_TREE_CAP");
        BOOST_LOG_TRIVIAL(warning) << "Print host delete stopped at the " << summary.reason << " cap after " << deleted
                                   << " deletions";
        const std::string detail = summary.reason == "depth"
                                       ? "more than " + std::to_string(Luminary::PrintHostIO::DELETE_TREE_MAX_DEPTH) +
                                             " nested folders"
                                       : "more than " + std::to_string(entry_cap) + " entries";
        error = _L("The folder is too large to delete") + "\n" + wxString::FromUTF8(detail.c_str());
        return PrintHostBrowseResult::Failed;
    }
    BOOST_LOG_TRIVIAL(warning) << "Print host delete stopped after " << deleted << " deletions: " << summary.reason;
    // The detail lines are English technical text, as every browse error's.
    if (!stop_error.empty())
        error = stop_error;
    else if (summary.reason == "name")
        error = _L("The folder could not be deleted") + "\na listed name is not valid";
    else
        error = _L("The folder could not be deleted") + "\n" + wxString::FromUTF8(summary.reason.c_str());
    return PrintHostBrowseResult::Failed;
}

// A locking queue with a blocking pop, used for the job and cancel queues below. The background
// upload thread is its only consumer in the tree, so it lives beside that use.
template<class T>
class Channel
{
public:
    using UniqueLock = std::unique_lock<std::mutex>;

    template<class Ptr>
    class Unlocker
    {
    public:
        Unlocker(UniqueLock lock) : m_lock(std::move(lock)) {}
        Unlocker(const Unlocker &other) noexcept
            : m_lock(std::move(other.m_lock))
        {} // the deleter is copied into the unique_ptr, so the lock moves out of a const source
        Unlocker(Unlocker &&other) noexcept : m_lock(std::move(other.m_lock)) {}
        Unlocker &operator=(const Unlocker &other) = delete;
        Unlocker &operator=(Unlocker &&other) { m_lock = std::move(other.m_lock); }

        void operator()(Ptr *) { m_lock.unlock(); }

    private:
        mutable UniqueLock m_lock; // moved out by the copy constructor
    };

    using Queue = std::deque<T>;
    using LockedConstPtr = std::unique_ptr<const Queue, Unlocker<const Queue>>;
    using LockedPtr = std::unique_ptr<Queue, Unlocker<Queue>>;

    Channel() {}
    ~Channel() {}

    void push(const T &item, bool silent = false)
    {
        {
            UniqueLock lock(m_mutex);
            m_queue.push_back(item);
        }
        if (!silent)
        {
            m_condition.notify_one();
        }
    }

    void push(T &&item, bool silent = false)
    {
        {
            UniqueLock lock(m_mutex);
            m_queue.push_back(std::forward<T>(item));
        }
        if (!silent)
        {
            m_condition.notify_one();
        }
    }

    T pop()
    {
        UniqueLock lock(m_mutex);
        m_condition.wait(lock, [this]() { return !m_queue.empty(); });
        auto item = std::move(m_queue.front());
        m_queue.pop_front();
        return item;
    }

    // Unlocked observer/hint. Thread unsafe! Keep in mind you need to re-verify the result after locking.
    size_t size_hint() const noexcept { return m_queue.size(); }

    LockedConstPtr lock_read() const { return LockedConstPtr(&m_queue, Unlocker<const Queue>(UniqueLock(m_mutex))); }

    LockedPtr lock_rw() { return LockedPtr(&m_queue, Unlocker<Queue>(UniqueLock(m_mutex))); }

private:
    Queue m_queue;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
};

struct PrintHostJobQueue::priv
{
    // One background thread blocks on channel_jobs, performs one upload at a time, and exits when
    // stop_bg_thread pushes an empty job.

    PrintHostJobQueue *q;

    Channel<PrintHostJob> channel_jobs;
    Channel<size_t> channel_cancels;
    size_t job_id = 0;
    int prev_progress = -1;
    fs::path source_to_remove;

    std::thread bg_thread;
    bool bg_exit = false;

    PrintHostQueueDialog *queue_dialog;

    priv(PrintHostJobQueue *q) : q(q) {}

    void emit_progress(int progress);
    void emit_error(wxString error);
    void emit_cancel(size_t id);
    void emit_info(wxString tag, wxString status);
    void start_bg_thread();
    void stop_bg_thread();
    void bg_thread_main();
    void progress_fn(Http::Progress progress, bool &cancel);
    void error_fn(wxString error);
    void info_fn(wxString tag, wxString status);
    void remove_source(const fs::path &path);
    void remove_source();
    void perform_job(PrintHostJob the_job);
};

PrintHostJobQueue::PrintHostJobQueue(PrintHostQueueDialog *queue_dialog) : p(new priv(this))
{
    p->queue_dialog = queue_dialog;
}

PrintHostJobQueue::~PrintHostJobQueue()
{
    if (p)
    {
        p->stop_bg_thread();
    }
}

void PrintHostJobQueue::priv::emit_progress(int progress)
{
    auto evt = new PrintHostQueueDialog::Event(DSKY::EVT_PRINTHOST_PROGRESS, queue_dialog->GetId(), job_id, progress);
    wxQueueEvent(queue_dialog, evt);
}

void PrintHostJobQueue::priv::emit_error(wxString error)
{
    auto evt = new PrintHostQueueDialog::Event(DSKY::EVT_PRINTHOST_ERROR, queue_dialog->GetId(), job_id,
                                               std::move(error));
    wxQueueEvent(queue_dialog, evt);
}

void PrintHostJobQueue::priv::emit_info(wxString tag, wxString status)
{
    auto evt = new PrintHostQueueDialog::Event(DSKY::EVT_PRINTHOST_INFO, queue_dialog->GetId(), job_id, std::move(tag),
                                               std::move(status));
    wxQueueEvent(queue_dialog, evt);
}

void PrintHostJobQueue::priv::emit_cancel(size_t id)
{
    auto evt = new PrintHostQueueDialog::Event(DSKY::EVT_PRINTHOST_CANCEL, queue_dialog->GetId(), id);
    wxQueueEvent(queue_dialog, evt);
}

void PrintHostJobQueue::priv::start_bg_thread()
{
    if (bg_thread.joinable())
    {
        return;
    }

    std::shared_ptr<priv> p2 = q->p;
    bg_thread = start_thread("pf_upload_queue", [p2]() { p2->bg_thread_main(); });
}

void PrintHostJobQueue::priv::stop_bg_thread()
{
    if (bg_thread.joinable())
    {
        bg_exit = true;
        channel_jobs.push(PrintHostJob()); // Push an empty job to wake up bg_thread in case it's sleeping
        bg_thread.detach();                // Let the background thread go, it should exit on its own
    }
}

void PrintHostJobQueue::priv::bg_thread_main()
{
    // bg thread entry point

    try
    {
        // Pick up jobs from the job channel:
        while (!bg_exit)
        {
            auto job = channel_jobs.pop(); // Sleeps in a cond var if there are no jobs
            if (job.empty())
            {
                // This happens when the thread is being stopped
                break;
            }

            source_to_remove = job.upload_data.source_path;

            BOOST_LOG_TRIVIAL(debug)
                << boost::format("PrintHostJobQueue/bg_thread: Received job: [%1%]: `%2%` -> `%3%`, cancelled: %4%") %
                       job_id % job.upload_data.upload_path % job.printhost->get_host() % job.cancelled;

            if (!job.cancelled)
            {
                // A job that throws fails on its own, so the jobs queued after it still run.
                try
                {
                    perform_job(std::move(job));
                }
                catch (const std::exception &e)
                {
                    BOOST_LOG_TRIVIAL(error) << "PrintHostJobQueue/bg_thread: job " << job_id << " threw: " << e.what();
                    DBG_COUNT_LOAD("PRINTHOST_UPLOAD_JOB_THREW");
                    emit_error(e.what());
                }
            }

            remove_source();
            job_id++;
        }
    }
    catch (const std::exception &e)
    {
        emit_error(e.what());
    }

    // Cleanup leftover files, if any
    remove_source();
    auto jobs = channel_jobs.lock_rw();
    for (const PrintHostJob &job : *jobs)
    {
        remove_source(job.upload_data.source_path);
    }
}

void PrintHostJobQueue::priv::progress_fn(Http::Progress progress, bool &cancel)
{
    if (cancel)
    {
        // When cancel is true from the start, Http indicates request has been cancelled
        emit_cancel(job_id);
        return;
    }

    if (bg_exit)
    {
        cancel = true;
        return;
    }

    if (channel_cancels.size_hint() > 0)
    {
        // Lock both queues
        auto cancels = channel_cancels.lock_rw();
        auto jobs = channel_jobs.lock_rw();

        for (size_t cancel_id : *cancels)
        {
            if (cancel_id == job_id)
            {
                cancel = true;
            }
            else if (cancel_id > job_id)
            {
                const size_t idx = cancel_id - job_id - 1;
                if (idx < jobs->size())
                {
                    jobs->at(idx).cancelled = true;
                    BOOST_LOG_TRIVIAL(debug) << boost::format("PrintHostJobQueue: Job id %1% cancelled") % cancel_id;
                    emit_cancel(cancel_id);
                }
            }
        }

        cancels->clear();
    }

    if (!cancel)
    {
        int gui_progress = progress.ultotal > 0 ? 100 * progress.ulnow / progress.ultotal : 0;
        if (gui_progress != prev_progress)
        {
            emit_progress(gui_progress);
            prev_progress = gui_progress;
        }
    }
}

void PrintHostJobQueue::priv::error_fn(wxString error)
{
    // check if transfer was not canceled before error occured - than do not show the error
    bool do_emit_err = true;
    if (channel_cancels.size_hint() > 0)
    {
        // Lock both queues
        auto cancels = channel_cancels.lock_rw();
        auto jobs = channel_jobs.lock_rw();

        for (size_t cancel_id : *cancels)
        {
            if (cancel_id == job_id)
            {
                do_emit_err = false;
                emit_cancel(job_id);
            }
            else if (cancel_id > job_id)
            {
                const size_t idx = cancel_id - job_id - 1;
                if (idx < jobs->size())
                {
                    jobs->at(idx).cancelled = true;
                    BOOST_LOG_TRIVIAL(debug) << boost::format("PrintHostJobQueue: Job id %1% cancelled") % cancel_id;
                    emit_cancel(cancel_id);
                }
            }
        }
        cancels->clear();
    }
    if (do_emit_err)
        emit_error(std::move(error));
}

void PrintHostJobQueue::priv::info_fn(wxString tag, wxString status)
{
    emit_info(tag, status);
}

void PrintHostJobQueue::priv::remove_source(const fs::path &path)
{
    if (!path.empty())
    {
        boost::system::error_code ec;
        fs::remove(path, ec);
        if (ec)
        {
            BOOST_LOG_TRIVIAL(error) << boost::format("PrintHostJobQueue: Error removing file `%1%`: %2%") % path % ec;
        }
    }
}

void PrintHostJobQueue::priv::remove_source()
{
    remove_source(source_to_remove);
    source_to_remove.clear();
}

void PrintHostJobQueue::priv::perform_job(PrintHostJob the_job)
{
    emit_progress(0); // Indicate the upload is starting

    bool success = the_job.printhost->upload(
        std::move(the_job.upload_data),
        [this](Http::Progress progress, bool &cancel) { this->progress_fn(std::move(progress), cancel); },
        [this](wxString error) { this->error_fn(std::move(error)); },
        [this](wxString tag, wxString host) { this->info_fn(std::move(tag), std::move(host)); });

    if (success)
    {
        emit_progress(100);
    }
}

void PrintHostJobQueue::enqueue(PrintHostJob job)
{
    p->start_bg_thread();
    p->queue_dialog->append_job(job);
    p->channel_jobs.push(std::move(job));
}

void PrintHostJobQueue::cancel(size_t id)
{
    p->channel_cancels.push(id);
}

} // namespace Luminary
