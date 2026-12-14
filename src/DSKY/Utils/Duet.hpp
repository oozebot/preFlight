///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2022 David Kocík @kocikdav, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2020 Manuel Coenen
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include <boost/property_tree/ptree_fwd.hpp>
#include <wx/string.h>

#include "PrintHost.hpp"
#include "luminary/io/printhost/DuetFileList.hpp"

namespace Luminary
{

class DynamicPrintConfig;
class Http;

class Duet : public PrintHost
{
public:
    explicit Duet(DynamicPrintConfig *config);
    // Ends a browse session that is still open.
    ~Duet() override;

    const char *get_name() const override;

    bool test(wxString &curl_msg) const override;
    wxString get_test_ok_msg() const override;
    wxString get_test_failed_msg(wxString &msg) const override;
    bool upload(PrintHostUpload upload_data, ProgressFn prorgess_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool has_auto_discovery() const override { return false; }
    bool can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override
    {
        return PrintHostPostUploadAction::StartPrint | PrintHostPostUploadAction::StartSimulation;
    }
    std::string get_host() const override { return host; }
    bool get_machine_limits(wxString &msg, MachineLimitsResult &result) const override;
    bool file_exists(const boost::filesystem::path &upload_path, wxString &error) const override;
    // The characters the Duet's FAT file system does not allow in a name.
    std::string get_unusable_symbols() const override;

    bool supports_folder_browsing() const override { return true; }
    PrintHostBrowseResult list_directory(const std::string &storage, const std::string &dir,
                                         std::vector<PrintHostDirEntry> &entries, wxString &error,
                                         const std::atomic<bool> *cancel) const override;
    PrintHostBrowseResult make_directory(const std::string &storage, const std::string &dir, wxString &error,
                                         const std::atomic<bool> *cancel) const override;
    PrintHostBrowseResult delete_entry(const std::string &storage, const std::string &path, bool is_directory,
                                       wxString &error, const std::atomic<bool> *cancel) const override;
    PrintHostBrowseResult job_file(const std::string &storage, std::string &path, wxString &error,
                                   const std::atomic<bool> *cancel) const override;
    // The standalone board's FAT card ignores case; the DSF host's file system does not. Before a browse
    // connect has resolved the transport the answer is true, so a doubtful match refuses a delete.
    bool names_ignore_case() const override;
    // A second begin keeps the session that is open. A begin whose connect fails opens nothing, and
    // every browse call then connects by itself and reports the failure.
    void begin_browse_session() const override;
    void end_browse_session() const override;

private:
    enum class ConnectionType
    {
        rrf,
        dsf,
        error
    }; // rrf = RepRapFirmware, dsf = DuetSoftwareFramework

    // Timeouts in seconds applied to every request of a folder-browsing call.
    struct BrowseLimits
    {
        long connect_timeout;
        long max_timeout;
    };
    static constexpr BrowseLimits BROWSE_LIMITS{4, 8};

    std::string host;
    std::string password;
    // Transport of the last successful browse connect; later browse calls probe only that one. Read
    // and written by the browse calls only, on the UI thread.
    mutable std::optional<ConnectionType> m_browse_transport;

    // The session begin_browse_session opened; every browse call uses it instead of its own until
    // end_browse_session. The DSF session key stays here and never reaches an error or the log. UI
    // thread only.
    struct BrowseSession
    {
        ConnectionType type;
        std::string key;
    };
    mutable std::optional<BrowseSession> m_session;

    // Whether this DSF decodes a request path twice (below DSF 3.7), read from machine/status by the
    // first DSF call that sends a path and kept for the host's life. Written on the UI thread while the
    // upload dialog browses, read on the upload thread after the host moved into the upload job.
    mutable std::optional<bool> m_dsf_decodes_twice;

    std::string get_upload_url(const std::string &filename, ConnectionType connectionType) const;
    std::string get_connect_url(const bool dsfUrl) const;
    std::string get_base_url() const;
    std::string timestamp_str() const;
    ConnectionType connect(wxString &msg) const;
    // limits, when set, bounds every request and keeps reply bodies out of msg and the log; only, when
    // set, probes that one transport.
    ConnectionType connect(wxString &msg, const BrowseLimits *limits, std::optional<ConnectionType> only) const;
    void disconnect(ConnectionType connectionType) const;
    void disconnect(ConnectionType connectionType, const BrowseLimits *limits) const;
    static void apply_limits(Http &http, const BrowseLimits *limits);
    // Connect for a browse call through the transport cache.
    ConnectionType browse_connect(wxString &msg) const;
    // Ends a browse call's session; never throws.
    void browse_disconnect(ConnectionType connectionType) const;
    // A browse call's session: the open browse session (owned false), or a new one through
    // browse_connect (owned true), which the call ends itself. session_key is the DSF key, empty for
    // the standalone transport.
    ConnectionType browse_open(wxString &msg, std::string &session_key, bool &owned) const;
    // Ends a standalone session after a 401 and connects again; false when no new session opened, and
    // then an open browse session is closed too.
    bool browse_reconnect() const;
    // Performs one browse request with the browse limits and the DSF session key when there is one.
    static PrintHostIO::HostReply browse_request(Http &http, const std::string &session_key);
    // One standalone browse request over an open session: a 401 reconnects once, and a 503 is repeated
    // by the listing's rule (PrintHostIO::RRF_MAX_503_RETRIES times, after rrf_503_wait_ms); cancel is
    // read before each wait, and a cancel returns the 503. url is called for each attempt.
    // session_open is cleared when a reconnect ended the session without opening a new one.
    PrintHostIO::HostReply rrf_browse_request(const std::function<std::string()> &url, const char *endpoint,
                                              const std::atomic<bool> *cancel, bool &session_open) const;
    // Lists a normalised folder over an open standalone session through rr_filelist pages.
    // session_open is cleared when a reconnect ends the session without opening a new one.
    PrintHostBrowseResult list_directory_rrf(const std::string &path, std::vector<PrintHostDirEntry> &entries,
                                             wxString &error, const std::atomic<bool> *cancel,
                                             bool &session_open) const;
    // What rr_fileinfo says of a file below the upload root: a file opens there (Present), none does
    // (Absent), or the reply could not tell (Unknown, detail set to the endpoint and the reason).
    enum class RrfFileState
    {
        Present,
        Absent,
        Unknown,
        Cancelled
    };
    // One rr_fileinfo request over an open standalone session, with the 401 and 503 handling of
    // rrf_browse_request.
    RrfFileState rrf_file_state(const std::string &path, const std::atomic<bool> *cancel, bool &session_open,
                                std::string &detail) const;
    // Deletes one entry over an open session. On the standalone transport a file is looked up with
    // rr_fileinfo before rr_delete, and again after an err 1; a folder's err 1 sets failure_detail and
    // returns nullopt, leaving it to a listing of the parent.
    std::optional<PrintHostBrowseResult> delete_entry_request(ConnectionType type, const std::string &session_key,
                                                              const std::string &path, bool is_directory,
                                                              wxString &error, const std::atomic<bool> *cancel,
                                                              bool &session_open, std::string &failure_detail) const;
    // Whether DSF paths are encoded twice: the kept answer, else one machine/status read on the call's
    // session. A read with no reply or a 5xx reply is made once more at once; a read that still fails
    // applies the decoded-twice default to this call only.
    bool resolve_dsf_decoding(const std::string &session_key) const;
    // Keeps the answer from a parsed machine/status; the decoded-twice default when neither version
    // key is readable.
    bool resolve_dsf_decoding_from(const boost::property_tree::ptree &status) const;
    // A path below the DSF upload root, encoded for this server's decoding.
    std::string dsf_path(const std::string &path, const std::string &session_key) const;
    bool start_print(wxString &msg, const std::string &filename, ConnectionType connectionType,
                     bool simulationMode) const;
    // The err of a standalone reply, 0 when it has none; nothing when the reply is not JSON. Never throws, since
    // it runs inside HTTP completion callbacks.
    std::optional<int> get_err_code_from_body(const std::string &body) const;
    bool send_gcode(const std::string &gcode, std::string &response, wxString &error_msg, ConnectionType connectionType,
                    const std::string &session_key = "") const;
    std::string parse_mcode_response(const std::string &response, const std::string &mcode) const;
};

} // namespace Luminary
