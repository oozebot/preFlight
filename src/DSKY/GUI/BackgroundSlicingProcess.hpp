///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Lukáš Matěna @lukasmatena, Tomáš Mészáros @tamasmeszaros, Filip Sykala @Jony01, Vojtěch Bubník @bubnikv, Enrico Turri @enricoturri1966, David Kocík @kocikdav, Oleksandra Iushchenko @YuSanka, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2019 John Drake @foxox
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>

#include <boost/thread.hpp>

#include <wx/event.h>

#include "EventBridge.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/layer/print/PrintBase.hpp"
#include "luminary/config/thumbnails/ThumbnailData.hpp"
#include "DSKY/Utils/PrintHost.hpp"
#include "luminary/gcode/interpret/GCodeProcessor.hpp"

namespace boost
{
namespace filesystem
{
class path;
}
} // namespace boost

namespace DSKY
{
struct PreparedPreview;
} // namespace DSKY

namespace Luminary
{

class AppConfig;
class DynamicPrintConfig;
class Model;

class SlicingStatusEvent : public wxEvent
{
public:
    SlicingStatusEvent(wxEventType eventType, int winid, const PrintBase::SlicingStatus &status)
        : wxEvent(winid, eventType), status(std::move(status))
    {
    }
    virtual wxEvent *Clone() const { return new SlicingStatusEvent(*this); }

    PrintBase::SlicingStatus status;
};

class SlicingProcessCompletedEvent : public wxEvent
{
public:
    enum StatusType
    {
        Finished,
        Cancelled,
        Error
    };

    SlicingProcessCompletedEvent(wxEventType eventType, int winid, StatusType status, std::exception_ptr exception)
        : wxEvent(winid, eventType), m_status(status), m_exception(exception)
    {
    }
    virtual wxEvent *Clone() const { return new SlicingProcessCompletedEvent(*this); }

    StatusType status() const { return m_status; }
    bool finished() const { return m_status == Finished; }
    bool success() const { return m_status == Finished; }
    bool cancelled() const { return m_status == Cancelled; }
    bool error() const { return m_status == Error; }
    // Unhandled error produced by stdlib or a Win32 structured exception, or an unhandled critical exception of
    // preFlight's own.
    bool critical_error() const;
    // Critical errors does invalidate plater except CopyFileError.
    bool invalidate_plater() const;
    // Only valid if error()
    void rethrow_exception() const
    {
        assert(this->error());
        assert(m_exception);
        std::rethrow_exception(m_exception);
    }
    // Produce a human readable message to be displayed by a notification or a message box.
    // 2nd parameter defines whether the output should be displayed with a monospace font.
    std::pair<std::string, bool> format_error_message() const;

private:
    StatusType m_status;
    std::exception_ptr m_exception;
};

wxDEFINE_EVENT(EVT_SLICING_UPDATE, SlicingStatusEvent);

// Print step IDs for keeping track of the print state.
enum BackgroundSlicingProcessStep
{
    bspsGCodeFinalize,
    bspsCount,
};

// Support for the GUI background processing (Slicing and G-code generation).
// As of now this class is not declared in Luminary::GUI due to the Perl bindings limits.
class BackgroundSlicingProcess
{
public:
    // Stop the background processing and finalize the bacgkround processing thread, remove temp files.
    ~BackgroundSlicingProcess();

    void set_temp_output_path(int bed_idx);
    void set_fff_print(Print *print)
    {
        if (m_fff_print != print)
            stop();
        m_fff_print = print;
    }
    void set_thumbnail_cb(ThumbnailsGeneratorCallback cb) { m_thumbnail_cb = cb; }
    void set_gcode_result(GCodeProcessorResult *result) { m_gcode_result = result; }

    GCodeProcessorResult *get_gcode_result() { return m_gcode_result; }

    // The Preview's preparation of a G-code result, run on the slicing thread as a run's last step (the CPU part of
    // loading the result into the Preview). Reports its progress in [0, 1] (1 at the end), polls `canceled` at every
    // report and throws CanceledException when it returns true.
    using PreviewPreparer = std::function<std::shared_ptr<DSKY::PreparedPreview>(
        const GCodeProcessorResult &result, const std::function<void(float)> &progress,
        const std::function<bool()> &canceled)>;
    // Called on the UI thread when a run starts: the preparer for that run, which captures what it reads of the UI's
    // state, or an empty one and the reason in `skip_reason` when the run prepares no Preview
    using PreviewPreparerFactory = std::function<PreviewPreparer(std::string &skip_reason)>;
    void set_preview_preparer_factory(PreviewPreparerFactory factory)
    {
        m_preview_preparer_factory = std::move(factory);
    }
    // The last run's prepared Preview, handed over once (UI thread). Null with the reason in `missing_reason` when
    // the run left none, and while a run is in flight (the slicing thread writes it).
    std::shared_ptr<DSKY::PreparedPreview> take_prepared_preview(std::string &missing_reason);

    void set_slicing_event_poster(DSKY::ISlicingEventPoster *poster) { m_slicing_event_poster = poster; }

    // Activate the FFF print.
    // Return true if changed.
    bool select_technology(PrinterTechnology tech);

    // Get the currently active printer technology.
    PrinterTechnology current_printer_technology() const;
    // Get the current print.
    const PrintBase *current_print() const { return m_print; }
    const Print *fff_print() const { return m_fff_print; }
    // Take the project path (if provided), extract the name of the project, run it through the macro processor and save it next to the project file.
    // If the project_path is empty, just run output_filepath().
    std::string output_filepath_for_project(const boost::filesystem::path &project_path);

    // Start the background processing. Returns false if the background processing was already running.
    // Called on the UI thread: it hands the preferences the worker reads to the Print before waking it.
    bool start();
    // The Preview Detail preference as a move count, 0 for no limit
    static size_t preview_detail_threshold(const AppConfig *config);
    // Cancel the background processing. Returns false if the background processing was not running.
    // A stopped background processing may be restarted with start().
    bool stop();
    // Cancel the background processing and reset the print. Returns false if the background processing was not running.
    // Useful when the Model or configuration is being changed drastically.
    bool reset();
    // The crash recovery's cancel: tells a running slice to stop at its next check and never waits for it, as
    // the slicing thread may be parked by a fault
    void cancel_without_waiting();

    // Apply config over the print. Returns false, if the new config values caused any of the already
    // processed steps to be invalidated, therefore the task will need to be restarted.
    // release_memory: after an invalidation of the exported G-code, compact the heap and trim the working
    // set. Pointless when a re-slice follows at once, so callers that restart automatically pass false.
    PrintBase::ApplyStatus apply(const Model &model, const DynamicPrintConfig &config,
                                 std::vector<std::string> *warnings = nullptr, bool release_memory = true);
    // After calling the apply() function, set_task() may be called to limit the task to be processed by process().
    void set_task(const PrintBase::TaskParams &params);
    // After calling apply, the empty() call will report whether there is anything to slice.
    bool empty() const;
    // Validate the print. Returns an empty string if valid, returns an error message if invalid.
    // Call validate before calling start().
    std::string validate(std::vector<std::string> *warnings = nullptr);

    // Export G-code directly from memory to specified path without re-slicing
    void direct_export_gcode(const std::string &path, bool path_on_removable_media);

    // Prepare upload job directly from memory without re-slicing.
    // Writes in-memory G-code to a temp file and sets it as the upload source.
    void direct_prepare_upload(Luminary::PrintHostJob &upload_job);

    // Copy of the sliced G-code text for Export to Script (throws ExportError when there is none), and the
    // script time limit the Print carries, both read on the UI thread before the export job starts.
    std::string copy_gcode_text() const;
    double preprocessing_timeout_seconds() const;

    // Set the export path of the G-code.
    // Once the path is set, the G-code
    void schedule_export(const std::string &path, bool export_path_on_removable_media);
    // Clear m_export_path.
    void reset_export();
    // Once the G-code export is scheduled, the apply() methods will do nothing.
    bool is_export_scheduled() const { return !m_export_path.empty(); }

    enum State
    {
        // m_thread  is not running yet, or it did not reach the STATE_IDLE yet (it does not wait on the condition yet).
        STATE_INITIAL = 0,
        // m_thread is waiting for the task to execute.
        STATE_IDLE,
        STATE_STARTED,
        // m_thread is executing a task.
        STATE_RUNNING,
        // m_thread finished executing a task, and it is waiting until the UI thread picks up the results.
        STATE_FINISHED,
        // m_thread finished executing a task, the task has been canceled by the UI thread, therefore the UI thread will not be notified.
        STATE_CANCELED,
        // m_thread exited the loop and it is going to finish. The UI thread should join on m_thread.
        STATE_EXIT,
        STATE_EXITED,
    };
    State state() const { return m_state; }
    bool idle() const { return m_state == STATE_IDLE; }
    bool running() const
    {
        return m_state == STATE_STARTED || m_state == STATE_RUNNING || m_state == STATE_FINISHED ||
               m_state == STATE_CANCELED;
    }
    // A slice is being computed right now: started or running, its result not yet complete.
    bool in_flight() const { return m_state == STATE_STARTED || m_state == STATE_RUNNING; }
    // Returns true if the last step of the active print was finished with success.
    // The "finished" flag is reset by the apply() method, if it changes the state of the print.
    // This "finished" flag does not account for the final export of the output file (.gcode or zipped PNGs),
    // and it does not account for the OctoPrint scheduling.
    bool finished() const { return m_print->finished(); }
    void finalize_gcode(const std::string &path, const bool path_on_removable_media);

private:
    void thread_proc();
    // Calls thread_proc(), catches all C++ exceptions and shows them using wxApp::OnUnhandledException().
    void thread_proc_safe() throw();
#ifdef _WIN32
    // Wrapper for Win32 structured exceptions. Win32 structured exception blocks and C++ exception blocks cannot be mixed in the same function.
    // Catch a SEH exception and return its ID or zero if no SEH exception has been catched.
    unsigned long thread_proc_safe_seh() throw();
    // Calls thread_proc_safe_seh(), rethrows a Luminary::HardCrash exception based on SEH exception
    // returned by thread_proc_safe_seh() and lets wxApp::OnUnhandledException() display it.
    void thread_proc_safe_seh_throw() throw();
#endif // _WIN32
    void join_background_thread();
    // To be called by Print::apply() through the Print::m_cancel_callback to stop the background
    // processing before changing any data of running or finalized milestones.
    // This function shall not trigger any UI update through the wxWidgets event.
    void stop_internal();

    // Helper to wrap the FFF slicing & G-code generation.
    void process_fff();
    // The run's last step on the slicing thread: the Preview's preparation of the exported result, when the run has
    // a preparer. A failure is counted and leaves the Preview to prepare on the UI thread; a cancel is rethrown.
    void prepare_preview();
    // Drops the last run's prepared Preview with the reason (UI thread; nothing while a run is in flight)
    void drop_prepared_preview(const char *reason);
    // After a run cancelled inside its Preview preparation: the G-code export is invalidated and its result reset,
    // as a slice cancelled before its end leaves them. UI thread, m_mutex held, the slicing thread idle.
    void discard_cancelled_preparation();

    // Call Print::process() and catch all exceptions into ex, thus no exception could be thrown
    // by this method. This exception behavior is required to combine C++ exceptions with Win32 SEH exceptions
    // on the same thread.
    void call_process(std::exception_ptr &ex) throw();

#ifdef _WIN32
    // Wrapper for Win32 structured exceptions. Win32 structured exception blocks and C++ exception blocks cannot be mixed in the same function.
    // Catch a SEH exception and return its ID or zero if no SEH exception has been catched.
    unsigned long call_process_seh(std::exception_ptr &ex) throw();
    // Calls call_process_seh(), rethrows a Luminary::HardCrash exception based on SEH exception
    // returned by call_process_seh().
    void call_process_seh_throw(std::exception_ptr &ex) throw();
#endif // _WIN32

    // Currently active print.
    PrintBase *m_print = nullptr;
    // Non-owned pointer to Print instance.
    Print *m_fff_print = nullptr;
    // Data structure, to which the G-code export writes its annotations.
    GCodeProcessorResult *m_gcode_result = nullptr;
    // The Preview preparation. The factory is set and called on the UI thread only. The run's preparer is written by
    // the UI thread in start() under m_mutex before the run starts and read by the slicing thread during it. The
    // prepared Preview, the reason it is missing and the cancelled flag are written by the slicing thread while the
    // run is in flight, and read or written by the UI thread under m_mutex only while none is (the state change
    // under m_mutex that ends a run hands them over).
    PreviewPreparerFactory m_preview_preparer_factory;
    PreviewPreparer m_preview_preparer;
    std::shared_ptr<DSKY::PreparedPreview> m_prepared_preview;
    std::string m_prepared_preview_missing{"no slice has run"};
    bool m_preview_prepare_cancelled{false};
    // Callback function, used to write thumbnails into gcode.
    ThumbnailsGeneratorCallback m_thumbnail_cb = nullptr;
    // Temporary G-code path no longer needed with memory-based processing
    // std::string 				m_temp_output_path;
    // Output path provided by the user. The output path may be set even if the slicing is running,
    // but once set, it cannot be re-set.
    std::string m_export_path;
    bool m_export_path_on_removable_media = false;
    // Thread, on which the background processing is executed. The thread will always be present
    // and ready to execute the slicing process.
    boost::thread m_thread;
    // Mutex and condition variable to synchronize m_thread with the UI thread.
    std::mutex m_mutex;
    std::condition_variable m_condition;
    State m_state = STATE_INITIAL;

    // For executing tasks from the background thread on UI thread synchronously (waiting for result) using wxWidgets CallAfter().
    // When the background proces is canceled, the UITask has to be invalidated as well, so that it will not be
    // executed on the UI thread referencing invalid data.
    struct UITask
    {
        enum State
        {
            Planned,
            Finished,
            Canceled,
        };
        State state = Planned;
        std::mutex mutex;
        std::condition_variable condition;
    };
    // Only one UI task may be planned by the background thread to be executed on the UI thread, as the background
    // thread is blocking until the UI thread calculation finishes.
    std::shared_ptr<UITask> m_ui_task;

    PrintState<BackgroundSlicingProcessStep, bspsCount> m_step_state;
    bool set_step_started(BackgroundSlicingProcessStep step);
    void set_step_done(BackgroundSlicingProcessStep step);
    bool is_step_done(BackgroundSlicingProcessStep step) const;
    bool invalidate_step(BackgroundSlicingProcessStep step);
    bool invalidate_all_steps();
    // If the background processing stop was requested, throw CanceledException.
    void throw_if_canceled() const
    {
        if (m_print->canceled())
            throw CanceledException();
    }
    // To be executed at the background thread.
    ThumbnailsList render_thumbnails(const ThumbnailsParams &params);
    // Execute task from background thread on the UI thread synchronously. Returns true if processed, false if cancelled before executing the task.
    bool execute_ui_task(std::function<void()> task);
    // To be called from inside m_mutex to cancel a planned UI task.
    static void cancel_ui_task(std::shared_ptr<BackgroundSlicingProcess::UITask> task);

    DSKY::ISlicingEventPoster *m_slicing_event_poster{nullptr};
};

}; // namespace Luminary
