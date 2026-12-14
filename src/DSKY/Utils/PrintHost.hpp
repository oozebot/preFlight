///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 David Kocík @kocikdav, Vojtěch Bubník @bubnikv, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <atomic>
#include <memory>
#include <set>
#include <string>
#include <functional>
#include <vector>
#include <boost/filesystem/path.hpp>

#include <wx/string.h>

#include <luminary/core/enum_bitmask.hpp>
#include <luminary/io/printhost/PrintHostDirEntry.hpp>
#include "Http.hpp"

class wxArrayString;

namespace Luminary
{
class DynamicPrintConfig;

enum class PrintHostPostUploadAction
{
    None,
    StartPrint,
    StartSimulation,
    QueuePrint
};
using PrintHostPostUploadActions = enum_bitmask<PrintHostPostUploadAction>;
ENABLE_ENUM_BITMASK_OPERATORS(PrintHostPostUploadAction);

struct PrintHostUpload
{
    boost::filesystem::path source_path;
    boost::filesystem::path upload_path;

    std::string group;
    std::string storage;

    PrintHostPostUploadAction post_action{PrintHostPostUploadAction::None};

    std::string data_json;
};

// Result of a folder-browsing call on a print host.
enum class PrintHostBrowseResult
{
    Ok,         // listed; or created, or the folder already existed
    NotFound,   // the folder does not exist on the host
    Failed,     // the request failed or was cancelled; error says why
    Unsupported // the host does not browse
};

class PrintHost
{
public:
    virtual ~PrintHost();

    typedef Http::ProgressFn ProgressFn;
    typedef std::function<void(wxString /* error */)> ErrorFn;
    typedef std::function<void(wxString /* tag */, wxString /* status */)> InfoFn;

    virtual const char *get_name() const = 0;

    virtual bool test(wxString &curl_msg) const = 0;
    virtual wxString get_test_ok_msg() const = 0;
    virtual wxString get_test_failed_msg(wxString &msg) const = 0;
    virtual bool upload(PrintHostUpload upload_data, ProgressFn prorgess_fn, ErrorFn error_fn,
                        InfoFn info_fn) const = 0;
    virtual bool has_auto_discovery() const = 0;
    // The mDNS service the network lookup queries. Hosts that announce themselves as OctoPrint keep the default.
    virtual const char *discovery_service() const { return "octoprint"; }
    virtual bool can_test() const = 0;
    virtual PrintHostPostUploadActions get_post_upload_actions() const = 0;
    // A print host usually does not support multiple printers, with the exception of Repetier server.
    virtual bool supports_multiple_printers() const { return false; }
    virtual std::string get_host() const = 0;
    virtual std::string get_notification_host() const { return get_host(); }

    // Support for Repetier server multiple groups & printers. Not supported by other print hosts.
    // Returns false if not supported. May throw HostNetworkError.
    virtual bool get_groups(wxArrayString & /* groups */) const { return false; }
    virtual bool get_printers(wxArrayString & /* printers */) const { return false; }
    // Support for PrusaLink uploading to different storage. Not supported by other print hosts.
    // Returns false if not supported or fail.
    virtual bool get_storage(wxArrayString & /*storage_path*/, wxArrayString & /*storage_name*/) const { return false; }
    virtual std::string get_unusable_symbols() const { return {}; }

    // Returns false if not supported. Fills the config strings with formatted M-codes.
    // Only Duet/RRF printers support this feature.
    struct MachineLimitsResult
    {
        std::string m566; // Jerk: "M566 X600 Y600 Z600 E3600 P1"
        std::string m201; // Max accel: "M201 X6000 Y6000 Z1200 E6000"
        std::string m203; // Max speed: "M203 X24000 Y24000 Z3000 E6000"
        std::string m204; // Print/travel accel (optional): "M204 P600 T6000"
        std::string m207; // Firmware retract (optional): "M207 S0.80 R-0.05 F4500 T4500 Z1.00"
    };
    virtual bool get_machine_limits(wxString &msg, MachineLimitsResult &result) const { return false; }

    // Check whether the file already exists on the print host before uploading.
    // Returns true when the file is known to exist. Returns false when it does not exist
    // or the check failed (network error, unsupported host); the upload proceeds either way.
    virtual bool file_exists(const boost::filesystem::path &upload_path, wxString &error) const { return false; }

    // Folder browsing for the upload dialog. `dir` is relative to the host's upload root (the Duet's
    // 0:/gcodes), uses forward slashes and has no leading or trailing slash; the empty string is the
    // root. `storage` names the host's storage; empty means the host's default root. `cancel` may be
    // null; when it is set, the call stops before its next request and returns Failed. `error` is set
    // whenever the result is not Ok: a translated sentence, optionally followed by a line of
    // technical detail.
    virtual bool supports_folder_browsing() const { return false; }
    virtual PrintHostBrowseResult list_directory(const std::string & /*storage*/, const std::string & /*dir*/,
                                                 std::vector<PrintHostDirEntry> & /*entries*/, wxString & /*error*/,
                                                 const std::atomic<bool> * /*cancel*/) const
    {
        return PrintHostBrowseResult::Unsupported;
    }
    // Creates one folder (its parents are created by the host where it does so). An already existing
    // folder is Ok.
    virtual PrintHostBrowseResult make_directory(const std::string & /*storage*/, const std::string & /*dir*/,
                                                 wxString & /*error*/, const std::atomic<bool> * /*cancel*/) const
    {
        return PrintHostBrowseResult::Unsupported;
    }

    // Deletes one file, or one folder that holds nothing; a folder with contents is Failed. dir is
    // relative to the upload root, forward slashes, no leading or trailing slash, never empty.
    virtual PrintHostBrowseResult delete_entry(const std::string & /*storage*/, const std::string & /*path*/,
                                               bool /*is_directory*/, wxString & /*error*/,
                                               const std::atomic<bool> * /*cancel*/) const
    {
        return PrintHostBrowseResult::Unsupported;
    }

    // The file the printer is printing, relative to the upload root; empty when it prints nothing
    // under that root.
    virtual PrintHostBrowseResult job_file(const std::string & /*storage*/, std::string & /*path*/,
                                           wxString & /*error*/, const std::atomic<bool> * /*cancel*/) const
    {
        return PrintHostBrowseResult::Unsupported;
    }
    // Whether the host's file system ignores the case of names, so a path that job_file returned is
    // compared with a listed entry ignoring ASCII case. Read after a job_file call that returned Ok.
    virtual bool names_ignore_case() const { return false; }

    // One browse session for the calls between begin and end (a walk); without it every call opens
    // its own. end is safe without begin and after a failure.
    virtual void begin_browse_session() const {}
    virtual void end_browse_session() const {}

    static PrintHost *get_print_host(DynamicPrintConfig *config);

protected:
    virtual wxString format_error(const std::string &body, const std::string &error, unsigned status) const;
};

namespace PrintHostIO
{
struct DeleteTreeSummary;
}

// Deletes dir and everything in it through the host's list_directory and delete_entry, files before
// subfolders and each folder after its contents; refuses the root; checks the printing file and the
// path rule before each folder; stops at the first failure or on cancel; one browse session for the
// whole walk; a thrown exception is caught as a stop with its text as the reason. summary reports
// what was deleted and, on a stop, where.
PrintHostBrowseResult print_host_delete_tree(const PrintHost &host, const std::string &storage, const std::string &dir,
                                             wxString &error, const std::atomic<bool> *cancel,
                                             const std::function<bool(const std::string &, size_t)> &progress,
                                             Luminary::PrintHostIO::DeleteTreeSummary &summary);

struct PrintHostJob
{
    PrintHostUpload upload_data;
    std::unique_ptr<PrintHost> printhost;
    bool cancelled = false;

    PrintHostJob() {}
    PrintHostJob(const PrintHostJob &) = delete;
    PrintHostJob(PrintHostJob &&other)
        : upload_data(std::move(other.upload_data)), printhost(std::move(other.printhost)), cancelled(other.cancelled)
    {
    }

    PrintHostJob(DynamicPrintConfig *config) : printhost(PrintHost::get_print_host(config)) {}

    PrintHostJob &operator=(const PrintHostJob &) = delete;
    PrintHostJob &operator=(PrintHostJob &&other)
    {
        upload_data = std::move(other.upload_data);
        printhost = std::move(other.printhost);
        cancelled = other.cancelled;
        return *this;
    }

    bool empty() const { return !printhost; }
    operator bool() const { return !!printhost; }
};
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

class PrintHostQueueDialog;
} // namespace DSKY

namespace Luminary
{
class PrintHostJobQueue
{
public:
    PrintHostJobQueue(DSKY::PrintHostQueueDialog *queue_dialog);
    PrintHostJobQueue(const PrintHostJobQueue &) = delete;
    PrintHostJobQueue(PrintHostJobQueue &&other) = delete;
    ~PrintHostJobQueue();

    PrintHostJobQueue &operator=(const PrintHostJobQueue &) = delete;
    PrintHostJobQueue &operator=(PrintHostJobQueue &&other) = delete;

    void enqueue(PrintHostJob job);
    void cancel(size_t id);

private:
    struct priv;
    std::shared_ptr<priv> p;
};
} // namespace Luminary
