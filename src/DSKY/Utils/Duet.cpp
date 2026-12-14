///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Oleksandra Iushchenko @YuSanka, David Kocík @kocikdav, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2020 Manuel Coenen
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "Duet.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/text/Json.hpp"
#include "luminary/io/printhost/DuetFileList.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <optional>
#include <thread>
#include <vector>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/nowide/convert.hpp>

#include <wx/frame.h>
#include <wx/event.h>
#include <wx/progdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/checkbox.h>

#include "luminary/config/catalog/PrintConfig.hpp"
#include "DSKY/GUI/GUI.hpp"
#include "DSKY/GUI/I18N.hpp"
#include "DSKY/GUI/MsgDialog.hpp"
#include "DSKY/GUI/format.hpp"
#include "Http.hpp"

#include <curl/curl.h>

namespace fs = boost::filesystem;
namespace pt = boost::property_tree;

namespace Luminary
{
namespace
{
std::string escape_string(const std::string &unescaped)
{
    std::string ret_val;
    CURL *curl = curl_easy_init();
    if (curl)
    {
        char *decoded = curl_easy_escape(curl, unescaped.c_str(), unescaped.size());
        if (decoded)
        {
            ret_val = std::string(decoded);
            curl_free(decoded);
        }
        curl_easy_cleanup(curl);
    }
    return ret_val;
}

// Detail line for a reply that could not be parsed.
const std::string MALFORMED_REPLY("malformed reply");

// Puts a multi-line curl message on one line.
std::string one_line(std::string text)
{
    std::replace(text.begin(), text.end(), '\n', ' ');
    return text;
}

// Technical detail of a failed browse request: the HTTP status, or curl's message when no reply
// arrived. Never the reply body, which can echo the request URL.
std::string browse_error_detail(const std::string &error, unsigned status)
{
    return status != 0 ? "HTTP " + std::to_string(status) : one_line(error);
}

// A browse call's error: the translated sentence, then a line of technical detail when there is one.
wxString browse_error(const wxString &sentence, const wxString &detail)
{
    return detail.empty() ? sentence : sentence + "\n" + detail;
}

wxString browse_error(const wxString &sentence, const std::string &detail)
{
    return browse_error(sentence, wxString::FromUTF8(detail.c_str()));
}

bool browse_cancelled(const std::atomic<bool> *cancel)
{
    return cancel != nullptr && cancel->load();
}

// A cancelled browse call is Failed with the detail "cancelled" and bumps no counter.
PrintHostBrowseResult cancelled_result(wxString &error)
{
    error = browse_error(_L("The request was cancelled"), std::string("cancelled"));
    return PrintHostBrowseResult::Failed;
}

// Counts and logs the entries a listing reply carried but the parser dropped.
void report_dropped_entries(const PrintHostIO::ParseStats &stats, const char *endpoint)
{
    for (int i = 0; i < stats.skipped; ++i)
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_ENTRY_SKIPPED");
    for (int i = 0; i < stats.bad_names; ++i)
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_BAD_NAME");
    if (stats.skipped > 0)
        BOOST_LOG_TRIVIAL(warning) << "Duet: " << endpoint << ": dropped " << stats.skipped
                                   << " entries with an unknown type or no name";
    if (stats.bad_names > 0)
        BOOST_LOG_TRIVIAL(warning) << "Duet: " << endpoint << ": dropped " << stats.bad_names
                                   << " entries whose name is not valid UTF-8";
}

// Runs a function when the scope ends, on every path out of it.
class ScopeExit
{
public:
    explicit ScopeExit(std::function<void()> fn) : m_fn(std::move(fn)) {}
    ~ScopeExit()
    {
        if (m_fn)
            m_fn();
    }
    ScopeExit(const ScopeExit &) = delete;
    ScopeExit &operator=(const ScopeExit &) = delete;

private:
    std::function<void()> m_fn;
};

// The upload root as RepRapFirmware names it in a query.
const std::string RRF_GCODES_DIR("0:/gcodes");

// RepRapFirmware's path buffer holds 120 bytes, the "0:/gcodes/" prefix included.
constexpr std::size_t RRF_MAX_PATH_BYTES = 120;

// The query value naming a normalised folder below the upload root.
std::string rrf_dir_value(const std::string &path)
{
    return path.empty() ? RRF_GCODES_DIR : RRF_GCODES_DIR + "/" + PrintHostIO::encode_path_segments(path);
}

// A browse path the caller must already pass normalised: true with out set when normalize_path
// accepts it and leaves it unchanged (no empty segment, no slash at either end, no backslash).
bool browse_path_valid(const std::string &in, std::string &out)
{
    return PrintHostIO::normalize_path(in, out) && out == in;
}

// what names the call for the log ("folder listing", "folder creation", "delete").
PrintHostBrowseResult refuse_bad_path(const char *what, wxString &error)
{
    BOOST_LOG_TRIVIAL(warning) << "Duet: " << what << " refused: the path is not normalised or has a . or .. segment";
    DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_BAD_PATH");
    error = _L("The folder path is not valid");
    return PrintHostBrowseResult::Failed;
}

// A listing or folder creation the standalone board would truncate to another path.
PrintHostBrowseResult refuse_long_rrf_path(const char *what, wxString &error)
{
    BOOST_LOG_TRIVIAL(warning) << "Duet: " << what << " refused: the path is longer than " << RRF_MAX_PATH_BYTES
                               << " bytes";
    DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_BAD_PATH");
    error = _L("The folder path is too long for the printer");
    return PrintHostBrowseResult::Failed;
}

// A delete refused before its request; why is English for the log.
PrintHostBrowseResult refuse_delete(wxString &error, const wxString &sentence, const char *why)
{
    BOOST_LOG_TRIVIAL(warning) << "Duet: delete refused: " << why;
    DBG_COUNT_LOAD("PRINTHOST_DELETE_REFUSED");
    error = sentence;
    return PrintHostBrowseResult::Failed;
}

// A delete whose request failed; text is the sentence and its detail line.
PrintHostBrowseResult delete_failed(wxString &error, const wxString &text)
{
    DBG_COUNT_LOAD("PRINTHOST_DELETE_FAIL");
    error = text;
    return PrintHostBrowseResult::Failed;
}

// The entry was gone before the delete reached it; the caller treats that as done.
PrintHostBrowseResult delete_not_found(wxString &error)
{
    BOOST_LOG_TRIVIAL(info) << "Duet: delete: the entry was already gone from the printer";
    DBG_COUNT_LOAD("PRINTHOST_DELETE_NOT_FOUND");
    error = _L("The entry was already gone from the printer");
    return PrintHostBrowseResult::NotFound;
}

// The printed file could not be read; a delete is refused on this answer. why is English for the log.
PrintHostBrowseResult job_file_unknown(wxString &error, const wxString &text, const std::string &why)
{
    BOOST_LOG_TRIVIAL(error) << "Duet: the printed file could not be read: " << one_line(why);
    DBG_COUNT_LOAD("PRINTHOST_JOB_FILE_UNKNOWN");
    error = text;
    return PrintHostBrowseResult::Failed;
}

// The DSF version could not be read; paths go out encoded twice, as every DSF below 3.7 decodes them.
void dsf_version_unknown(const std::string &why)
{
    BOOST_LOG_TRIVIAL(warning) << "Duet: the DSF version could not be read (" << one_line(why)
                               << "); paths are encoded for a server that decodes them twice";
    DBG_COUNT_LOAD("PRINTHOST_DSF_VERSION_UNKNOWN");
}

// A machine/status read a second attempt can cure: no reply arrived (status 0), or the server answered 5xx.
bool dsf_version_read_retryable(long status)
{
    return status == 0 || (status >= 500 && status <= 599);
}

// Waits before 503 retry number retry (1 for the first) and counts it; the waits and their number are
// the core's rule, shared by listings and every other standalone browse request. false, without
// waiting, once cancelled.
bool rrf_wait_before_retry(int retry, const std::atomic<bool> *cancel, const char *endpoint)
{
    if (browse_cancelled(cancel))
        return false;
    const int ms = PrintHostIO::rrf_503_wait_ms(retry);
    BOOST_LOG_TRIVIAL(info) << "Duet: " << endpoint << ": HTTP 503, retry " << retry << " after " << ms << " ms";
    DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_RETRY_503");
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    return true;
}

// The detail of a failed standalone browse request; a 503 reaches the caller only after the retries.
std::string rrf_reply_detail(const PrintHostIO::HostReply &reply)
{
    return reply.status == 503 ? PrintHostIO::rrf_503_exhausted_reason(PrintHostIO::RRF_MAX_503_RETRIES)
                               : browse_error_detail(reply.transport_error, unsigned(reply.status));
}

// The err of a standalone reply, which must hold one; nothing for a reply that is not JSON or has none.
std::optional<int> rrf_err_code(const std::string &body)
{
    try
    {
        pt::ptree root;
        read_json_bounded(body, root);
        const boost::optional<int> err = root.get_optional<int>("err");
        if (err)
            return *err;
    }
    catch (const pt::ptree_error &)
    {
    }
    return std::nullopt;
}

#ifdef PREFLIGHT_TEST_HOOKS
// A test hook's switch: the variable is set and not "0".
bool test_hook_on(const char *name)
{
    const char *value = std::getenv(name);
    return value != nullptr && *value != '\0' && std::string(value) != "0";
}
#endif
} // namespace

Duet::Duet(DynamicPrintConfig *config)
    : host(config->opt_string("print_host")), password(config->opt_string("printhost_apikey"))
{
}

Duet::~Duet()
{
    end_browse_session();
}

const char *Duet::get_name() const
{
    return "Duet";
}

bool Duet::test(wxString &msg) const
{
    auto connectionType = connect(msg);
    disconnect(connectionType);

    return connectionType != ConnectionType::error;
}

wxString Duet::get_test_ok_msg() const
{
    return _(L("Connection to Duet works correctly."));
}

wxString Duet::get_test_failed_msg(wxString &msg) const
{
    return DSKY::format_wxstr("%s: %s", _L("Could not connect to Duet"), msg);
}

bool Duet::upload(PrintHostUpload upload_data, ProgressFn prorgess_fn, ErrorFn error_fn, InfoFn info_fn) const
{
    wxString connect_msg;
    auto connectionType = connect(connect_msg);
    if (connectionType == ConnectionType::error)
    {
        error_fn(std::move(connect_msg));
        return false;
    }

    bool res = true;
    bool dsf = (connectionType == ConnectionType::dsf);

    // The DSF path is encoded for the server's decoding, which the first DSF call that sends a path reads.
    if (dsf)
        resolve_dsf_decoding(DSKY::into_u8(connect_msg));
    auto upload_cmd = get_upload_url(upload_data.upload_path.string(), connectionType);
    BOOST_LOG_TRIVIAL(info) << boost::format(
                                   "Duet: Uploading file %1%, filepath: %2%, post_action: %3%, command: %4%") %
                                   upload_data.source_path % upload_data.upload_path % int(upload_data.post_action) %
                                   upload_cmd;

    auto http = (dsf ? Http::put(std::move(upload_cmd)) : Http::post(std::move(upload_cmd)));
    if (dsf)
    {
        http.set_put_body(upload_data.source_path);
        // Send the session key when one is present
        if (!connect_msg.empty())
            http.header("X-Session-Key", DSKY::into_u8(connect_msg));
    }
    else
    {
        http.set_post_body(upload_data.source_path);
    }
    http.on_complete(
            [&](std::string body, unsigned status)
            {
                BOOST_LOG_TRIVIAL(debug) << boost::format("Duet: File uploaded: HTTP %1%: %2%") % status % body;

                const std::optional<int> err_code = dsf ? std::optional<int>(status == 201 ? 0 : 1)
                                                        : get_err_code_from_body(body);
                if (!err_code)
                {
                    // Whether the file arrived is not known, so the upload is reported as failed.
                    BOOST_LOG_TRIVIAL(error) << "Duet: rr_upload returned a reply that is not JSON";
                    DBG_COUNT_LOAD("PRINTHOST_REPLY_NOT_JSON");
                    error_fn(_L("The printer's reply could not be read"));
                    res = false;
                }
                else if (*err_code != 0)
                {
                    BOOST_LOG_TRIVIAL(error)
                        << boost::format("Duet: Request completed but error code was received: %1%") % *err_code;
                    error_fn(format_error(body, L("Unknown error occured"), 0));
                    res = false;
                }
                else if (upload_data.post_action == PrintHostPostUploadAction::StartPrint)
                {
                    wxString errormsg;
                    res = start_print(errormsg, upload_data.upload_path.string(), connectionType, false);
                    if (!res)
                    {
                        error_fn(std::move(errormsg));
                    }
                }
                else if (upload_data.post_action == PrintHostPostUploadAction::StartSimulation)
                {
                    wxString errormsg;
                    res = start_print(errormsg, upload_data.upload_path.string(), connectionType, true);
                    if (!res)
                    {
                        error_fn(std::move(errormsg));
                    }
                }
            })
        .on_error(
            [&](std::string body, std::string error, unsigned status)
            {
                BOOST_LOG_TRIVIAL(error) << boost::format("Duet: Error uploading file: %1%, HTTP %2%, body: `%3%`") %
                                                error % status % body;
                error_fn(format_error(body, error, status));
                res = false;
            })
        .on_progress(
            [&](Http::Progress progress, bool &cancel)
            {
                prorgess_fn(std::move(progress), cancel);
                if (cancel)
                {
                    // Upload was canceled
                    BOOST_LOG_TRIVIAL(info) << "Duet: Upload canceled";
                    res = false;
                }
            })
        .perform_sync();

    disconnect(connectionType);

    return res;
}

Duet::ConnectionType Duet::connect(wxString &msg) const
{
    return connect(msg, nullptr, std::nullopt);
}

// Try DSF first (preferred for oozeBot Rapid / SBC-based Duets), fall back to RRF
Duet::ConnectionType Duet::connect(wxString &msg, const BrowseLimits *limits, std::optional<ConnectionType> only) const
{
    auto res = ConnectionType::error;
    const bool probe_dsf = !only || *only == ConnectionType::dsf;
    const bool probe_rrf = !only || *only == ConnectionType::rrf;

    // RRF fallback - used when DSF connection fails or returns an unexpected response
    auto try_rrf = [&]()
    {
        auto rrfUrl = get_connect_url(false);
        auto rrfHttp = Http::get(std::move(rrfUrl));
        apply_limits(rrfHttp, limits);
        rrfHttp
            .on_error(
                [&](std::string body, std::string error, unsigned status)
                {
                    if (limits != nullptr)
                    {
                        // A reply body can echo the request URL, which carries the password.
                        BOOST_LOG_TRIVIAL(error) << "Duet: rr_connect failed: HTTP " << status;
                        msg = wxString::FromUTF8(browse_error_detail(error, status).c_str());
                        return;
                    }
                    BOOST_LOG_TRIVIAL(error)
                        << boost::format("Duet: Error connecting: %1%, HTTP %2%, body: `%3%`") % error % status % body;
                    msg = format_error(body, error, status);
                })
            .on_complete(
                [&](std::string body, unsigned)
                {
                    if (limits == nullptr)
                    {
                        BOOST_LOG_TRIVIAL(debug) << boost::format("Duet: Got: %1%") % body;
                    }

                    const std::optional<int> err_code = get_err_code_from_body(body);
                    if (!err_code)
                    {
                        // Another web server at the address: the connect fails with a message, never an exception.
                        BOOST_LOG_TRIVIAL(error) << "Duet: rr_connect returned a reply that is not JSON";
                        DBG_COUNT_LOAD("PRINTHOST_REPLY_NOT_JSON");
                        msg = limits != nullptr ? wxString::FromUTF8(MALFORMED_REPLY.c_str())
                                                : _L("The printer's reply could not be read");
                        return;
                    }
                    switch (*err_code)
                    {
                    case 0:
                        res = ConnectionType::rrf;
                        break;
                    case 1:
                        msg = format_error(body, L("Wrong password"), 0);
                        break;
                    case 2:
                        msg = format_error(body, L("Could not get resources to create a new connection"), 0);
                        break;
                    default:
                        msg = format_error(body, L("Unknown error occured"), 0);
                        break;
                    }
                })
            .perform_sync();
    };

    if (!probe_dsf)
    {
        if (probe_rrf)
            try_rrf();
        return res;
    }

    auto url = get_connect_url(true); // DSF first

    auto http = Http::get(std::move(url));
    apply_limits(http, limits);
    http.on_error(
            [&](std::string body, std::string error, unsigned status)
            {
                // DSF failed at HTTP level - fall back to RRF
                if (probe_rrf)
                {
                    try_rrf();
                    return;
                }
                BOOST_LOG_TRIVIAL(error) << "Duet: machine/connect failed: HTTP " << status;
                msg = wxString::FromUTF8(browse_error_detail(error, status).c_str());
            })
        .on_complete(
            [&](std::string body, unsigned)
            {
                try
                {
                    pt::ptree root;
                    read_json_bounded(body, root);
                    auto key = root.get_optional<std::string>("sessionKey");
                    if (key)
                        msg = boost::nowide::widen(*key);
                    res = ConnectionType::dsf;
                }
                catch (const std::exception &)
                {
                    if (!probe_rrf)
                    {
                        BOOST_LOG_TRIVIAL(error) << "Duet: machine/connect returned a reply that is not DSF JSON";
                        msg = wxString::FromUTF8(MALFORMED_REPLY.c_str());
                        return;
                    }
                    // DSF returned HTTP 200 but not valid DSF JSON - fall back to RRF
                    if (limits != nullptr)
                    {
                        BOOST_LOG_TRIVIAL(info) << "DSF connect returned non-JSON response, falling back to RRF";
                    }
                    else
                    {
                        BOOST_LOG_TRIVIAL(info)
                            << "DSF connect returned non-JSON response, falling back to RRF: " << body;
                    }
                    try_rrf();
                }
            })
        .perform_sync();

    return res;
}

void Duet::disconnect(ConnectionType connectionType) const
{
    disconnect(connectionType, nullptr);
}

void Duet::disconnect(ConnectionType connectionType, const BrowseLimits *limits) const
{
    // we don't need to disconnect from DSF or if it failed anyway
    if (connectionType != ConnectionType::rrf)
    {
        return;
    }
    auto url = (boost::format("%1%rr_disconnect") % get_base_url()).str();

    auto http = Http::get(std::move(url));
    apply_limits(http, limits);
    http.on_error(
            [&](std::string body, std::string error, unsigned status)
            {
                // we don't care about it, if disconnect is not working Duet will disconnect automatically after some time
                if (limits != nullptr)
                {
                    BOOST_LOG_TRIVIAL(error) << "Duet: rr_disconnect failed: HTTP " << status;
                    return;
                }
                BOOST_LOG_TRIVIAL(error) << boost::format("Duet: Error disconnecting: %1%, HTTP %2%, body: `%3%`") %
                                                error % status % body;
            })
        .perform_sync();
}

void Duet::apply_limits(Http &http, const BrowseLimits *limits)
{
    // Without limits the request keeps the Http defaults.
    if (limits != nullptr)
        http.timeout_connect(limits->connect_timeout).timeout_max(limits->max_timeout);
}

Duet::ConnectionType Duet::browse_connect(wxString &msg) const
{
    const ConnectionType type = connect(msg, &BROWSE_LIMITS, m_browse_transport);
    if (type == ConnectionType::error)
        m_browse_transport.reset();
    else
        m_browse_transport = type;
    return type;
}

void Duet::browse_disconnect(ConnectionType connectionType) const
{
    // Runs from a scope guard, so nothing may escape.
    try
    {
        disconnect(connectionType, &BROWSE_LIMITS);
    }
    catch (const std::exception &e)
    {
        BOOST_LOG_TRIVIAL(error) << "Duet: rr_disconnect failed: " << e.what();
    }
    catch (...)
    {
        BOOST_LOG_TRIVIAL(error) << "Duet: rr_disconnect failed: unknown exception";
    }
}

PrintHostIO::HostReply Duet::browse_request(Http &http, const std::string &session_key)
{
    apply_limits(http, &BROWSE_LIMITS);
    if (!session_key.empty())
        http.header("X-Session-Key", session_key);

    PrintHostIO::HostReply reply;
    http.on_complete(
            [&](std::string body, unsigned status)
            {
                reply.status = status;
                reply.body = std::move(body);
            })
        .on_error(
            [&](std::string body, std::string error, unsigned status)
            {
                reply.status = status;
                reply.body = std::move(body);
                reply.transport_error = std::move(error);
            })
        .perform_sync();
    return reply;
}

Duet::ConnectionType Duet::browse_open(wxString &msg, std::string &session_key, bool &owned) const
{
    if (m_session)
    {
        owned = false;
        session_key = m_session->key;
        return m_session->type;
    }
    owned = true;
    const ConnectionType type = browse_connect(msg);
    if (type == ConnectionType::error)
    {
        session_key.clear();
        return type;
    }
    // The DSF session key moves out of msg, so it never reaches an error.
    session_key = type == ConnectionType::dsf ? DSKY::into_u8(msg) : std::string();
    msg.clear();
    return type;
}

bool Duet::browse_reconnect() const
{
    browse_disconnect(ConnectionType::rrf);
    bool open = false;
    try
    {
        wxString msg;
        open = browse_connect(msg) == ConnectionType::rrf;
    }
    catch (const pt::ptree_error &e)
    {
        // A parse error ends the request as Unauthorized. A connect reply that is not JSON fails the connect instead.
        m_browse_transport.reset();
        BOOST_LOG_TRIVIAL(error) << "Duet: rr_connect reply could not be parsed on reconnect: " << e.what();
    }
    // The board keys its session to this client, so an open browse session ended with the old one.
    if (!open)
        m_session.reset();
    return open;
}

PrintHostIO::HostReply Duet::rrf_browse_request(const std::function<std::string()> &url, const char *endpoint,
                                                const std::atomic<bool> *cancel, bool &session_open) const
{
    bool reconnected = false;
    int retries_503 = 0;
    for (;;)
    {
        Http http = Http::get(url());
        PrintHostIO::HostReply reply = browse_request(http, std::string());
        BOOST_LOG_TRIVIAL(info) << "Duet: " << endpoint << " GET: HTTP " << reply.status;
        if (reply.status == 401 && !reconnected)
        {
            // An idle session is answered with 401 before the request runs, so repeating it is safe.
            reconnected = true;
            session_open = browse_reconnect();
            if (!session_open)
            {
                BOOST_LOG_TRIVIAL(error) << "Duet: " << endpoint << ": the reconnect after HTTP 401 failed";
                return reply;
            }
            BOOST_LOG_TRIVIAL(info) << "Duet: " << endpoint << ": connected again after HTTP 401";
            continue;
        }
        // A cancel returns the 503 without a wait; the caller reads the flag.
        if (reply.status == 503 && retries_503 < PrintHostIO::RRF_MAX_503_RETRIES &&
            rrf_wait_before_retry(retries_503 + 1, cancel, endpoint))
        {
            ++retries_503;
            continue;
        }
        return reply;
    }
}

bool Duet::resolve_dsf_decoding(const std::string &session_key) const
{
    if (m_dsf_decodes_twice)
        return *m_dsf_decodes_twice;
    const auto read_status = [this, &session_key]()
    {
        Http http = Http::get(get_base_url() + "machine/status");
        PrintHostIO::HostReply reply = browse_request(http, session_key);
        BOOST_LOG_TRIVIAL(info) << "Duet: machine/status GET for the DSF version: HTTP " << reply.status;
        return reply;
    };
    PrintHostIO::HostReply reply = read_status();
    if (dsf_version_read_retryable(reply.status))
    {
        // A dropped request or a busy server is asked once more, at once, before the default applies.
        BOOST_LOG_TRIVIAL(info) << "Duet: machine/status for the DSF version failed ("
                                << browse_error_detail(reply.transport_error, unsigned(reply.status))
                                << "); reading it once more";
        DBG_COUNT_LOAD("PRINTHOST_DSF_VERSION_RETRIED");
        reply = read_status();
    }
    if (reply.status != 200)
    {
        // Left unread, so the next call that sends a path reads it again.
        dsf_version_unknown("machine/status: " + browse_error_detail(reply.transport_error, unsigned(reply.status)));
        return true;
    }
    pt::ptree status;
    try
    {
        read_json_bounded(reply.body, status);
    }
    catch (const pt::ptree_error &e)
    {
        // A reply that is not JSON names no version; the empty tree applies the default below.
        BOOST_LOG_TRIVIAL(warning) << "Duet: machine/status reply could not be parsed: " << e.what();
        status.clear();
    }
    return resolve_dsf_decoding_from(status);
}

bool Duet::resolve_dsf_decoding_from(const pt::ptree &status) const
{
    if (m_dsf_decodes_twice)
        return *m_dsf_decodes_twice;
    // DSF 3.4 names its version in state.dsfVersion, 3.5 and later in sbc.dsf.version.
    std::string version;
    bool hidden = false;
#ifdef PREFLIGHT_TEST_HOOKS
    hidden = test_hook_on("PREFLIGHT_PRINTHOST_DSF_VERSION_HIDE");
#endif
    if (!hidden)
    {
        for (const char *key : {"state.dsfVersion", "sbc.dsf.version"})
        {
            const boost::optional<std::string> value = status.get_optional<std::string>(key);
            // A JSON null reads as the text "null".
            if (value && !value->empty() && *value != "null")
            {
                version = *value;
                break;
            }
        }
    }
    if (version.empty())
    {
        dsf_version_unknown(hidden ? "test hook" : "neither state.dsfVersion nor sbc.dsf.version is set");
        m_dsf_decodes_twice = true;
        return true;
    }
    m_dsf_decodes_twice = PrintHostIO::dsf_decodes_twice(version);
    BOOST_LOG_TRIVIAL(info) << "Duet: DSF " << one_line(version) << " decodes a request path "
                            << (*m_dsf_decodes_twice ? "twice" : "once");
    return *m_dsf_decodes_twice;
}

std::string Duet::dsf_path(const std::string &path, const std::string &session_key) const
{
    return PrintHostIO::dsf_encode_path(path, resolve_dsf_decoding(session_key));
}

void Duet::begin_browse_session() const
{
    if (m_session)
        return;
    try
    {
        wxString msg;
        const ConnectionType type = browse_connect(msg);
        if (type == ConnectionType::error)
        {
            BOOST_LOG_TRIVIAL(warning) << "Duet: browse session: could not connect; each call connects by itself";
            return;
        }
        m_session = BrowseSession{type, type == ConnectionType::dsf ? DSKY::into_u8(msg) : std::string()};
        BOOST_LOG_TRIVIAL(info) << "Duet: browse session opened";
    }
    catch (const pt::ptree_error &e)
    {
        // A parse error; each call then connects by itself and reports it.
        m_browse_transport.reset();
        BOOST_LOG_TRIVIAL(error) << "Duet: browse session: the connect reply could not be parsed: " << e.what();
    }
    catch (const std::exception &e)
    {
        BOOST_LOG_TRIVIAL(error) << "Duet: browse session: the connect failed: " << e.what();
    }
}

void Duet::end_browse_session() const
{
    if (!m_session)
        return;
    const ConnectionType type = m_session->type;
    m_session.reset();
    // Never throws; a DSF session needs no request and times out on the server.
    browse_disconnect(type);
    BOOST_LOG_TRIVIAL(info) << "Duet: browse session ended";
}

std::string Duet::get_unusable_symbols() const
{
    return "\\:*?\"<>|";
}

PrintHostBrowseResult Duet::list_directory(const std::string & /*storage*/, const std::string &dir,
                                           std::vector<PrintHostDirEntry> &entries, wxString &error,
                                           const std::atomic<bool> *cancel) const
{
    entries.clear();
    error.clear();
    bool connected = false;
    try
    {
        // The root (empty) is valid here only.
        std::string path;
        if (!browse_path_valid(dir, path))
            return refuse_bad_path("folder listing", error);
        // The standalone board truncates a long dir and would list another folder.
        if (m_browse_transport == ConnectionType::rrf && !PrintHostIO::path_fits_rrf(path))
            return refuse_long_rrf_path("folder listing", error);
        if (browse_cancelled(cancel))
            return cancelled_result(error);

        wxString connect_msg;
        std::string session_key;
        bool owned = false;
        const ConnectionType type = browse_open(connect_msg, session_key, owned);
        if (type == ConnectionType::error)
        {
            BOOST_LOG_TRIVIAL(error) << "Duet: folder listing: could not connect";
            DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
            error = browse_error(_L("Could not connect to the printer"), connect_msg);
            return PrintHostBrowseResult::Failed;
        }
        connected = true;
        // Cleared when a standalone reconnect ended the session without opening a new one.
        bool session_open = true;
        ScopeExit end_session(
            [this, type, owned, &session_open]()
            {
                if (owned && session_open)
                    browse_disconnect(type);
            });

        if (type == ConnectionType::rrf)
        {
            // The transport is known only now when no earlier call cached it.
            if (!PrintHostIO::path_fits_rrf(path))
                return refuse_long_rrf_path("folder listing", error);
            return list_directory_rrf(path, entries, error, cancel, session_open);
        }

        if (browse_cancelled(cancel))
            return cancelled_result(error);

        std::string url = get_base_url() + "machine/directory/gcodes";
        if (!path.empty())
            url += "/" + dsf_path(path, session_key);
        Http http = Http::get(std::move(url));
        const PrintHostIO::HostReply reply = browse_request(http, session_key);
        BOOST_LOG_TRIVIAL(info) << "Duet: machine/directory GET: HTTP " << reply.status;

        if (reply.status == 200)
        {
            std::vector<PrintHostDirEntry> parsed;
            PrintHostIO::ParseStats stats;
            std::string reason;
            if (!PrintHostIO::parse_dsf_directory(reply.body, parsed, stats, reason))
            {
                BOOST_LOG_TRIVIAL(error) << "Duet: machine/directory GET: " << reason;
                DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
                error = browse_error(_L("The printer's reply could not be read"), MALFORMED_REPLY);
                return PrintHostBrowseResult::Failed;
            }
            report_dropped_entries(stats, "machine/directory GET");
            entries = std::move(parsed);
            return PrintHostBrowseResult::Ok;
        }
        if (reply.status == 404)
        {
            DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_NOT_FOUND");
            error = _L("The folder was not found on the printer");
            return PrintHostBrowseResult::NotFound;
        }
        if (reply.status == 0)
            BOOST_LOG_TRIVIAL(error) << "Duet: machine/directory GET failed: " << one_line(reply.transport_error);
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
        error = browse_error(_L("The folder could not be listed"),
                             browse_error_detail(reply.transport_error, unsigned(reply.status)));
        return PrintHostBrowseResult::Failed;
    }
    catch (const pt::ptree_error &e)
    {
        // A reply that is not JSON.
        entries.clear();
        if (!connected)
            m_browse_transport.reset();
        BOOST_LOG_TRIVIAL(error) << "Duet: folder listing: the reply could not be parsed: " << e.what();
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
        error = browse_error(_L("The printer's reply could not be read"), MALFORMED_REPLY);
        return PrintHostBrowseResult::Failed;
    }
}

PrintHostBrowseResult Duet::list_directory_rrf(const std::string &path, std::vector<PrintHostDirEntry> &entries,
                                               wxString &error, const std::atomic<bool> *cancel,
                                               bool &session_open) const
{
    // One page from first; the standalone session is keyed to this client, so no session header.
    const auto fetch = [this, &path](int first)
    {
        Http http = Http::get(get_base_url() + "rr_filelist?dir=" + rrf_dir_value(path) +
                              "&first=" + std::to_string(first) + "&" + timestamp_str());
        PrintHostIO::HostReply reply = browse_request(http, std::string());
        BOOST_LOG_TRIVIAL(info) << "Duet: rr_filelist GET first=" << first << ": HTTP " << reply.status;
        return reply;
    };
    // An idle session is answered with 401: end it and open a new one, once per listing.
    const auto reconnect = [this, &session_open]()
    {
        session_open = browse_reconnect();
        if (!session_open)
            BOOST_LOG_TRIVIAL(error) << "Duet: rr_filelist: the reconnect after HTTP 401 failed";
        return session_open;
    };
    // A 503 waits by the shared rule; a cancel skips the wait and list_rrf then stops before its next fetch.
    const auto wait_before_retry = [cancel](int retry)
    {
        rrf_wait_before_retry(retry, cancel, "rr_filelist");
    };

    // The 503 retries are counted where they wait, so list_rrf's own count is not added.
    PrintHostIO::RrfListResult result = PrintHostIO::list_rrf(fetch, reconnect, wait_before_retry, cancel);

    for (int i = 0; i < result.reconnects; ++i)
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_RECONNECT");

    using PrintHostIO::RrfListStatus;
    if (result.status == RrfListStatus::Ok)
    {
        report_dropped_entries(result.stats, "rr_filelist GET");
        entries = std::move(result.entries);
        return PrintHostBrowseResult::Ok;
    }
    if (result.status == RrfListStatus::Cancelled)
        return cancelled_result(error);

    // The core's reason is English and carries no URL: a status, an err code, curl's message or the
    // 503 retries run out.
    const std::string detail = "rr_filelist: " + one_line(result.reason);
    BOOST_LOG_TRIVIAL(error) << "Duet: folder listing failed: " << detail << " after " << result.pages << " pages";
    switch (result.status)
    {
    case RrfListStatus::NotFound:
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_NOT_FOUND");
        error = _L("The folder was not found on the printer");
        return PrintHostBrowseResult::NotFound;
    case RrfListStatus::Unmounted:
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
        error = browse_error(_L("The printer's SD card is not mounted"), detail);
        return PrintHostBrowseResult::Failed;
    case RrfListStatus::Malformed:
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
        error = browse_error(_L("The printer's reply could not be read"), detail);
        return PrintHostBrowseResult::Failed;
    case RrfListStatus::Stalled:
        // A page whose next does not advance would repeat forever; the partial listing is discarded.
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_PAGE_STALL");
        error = browse_error(_L("The folder could not be listed"), detail);
        return PrintHostBrowseResult::Failed;
    case RrfListStatus::PageCap:
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_PAGE_CAP");
        error = browse_error(_L("The folder is too large to list"), detail);
        return PrintHostBrowseResult::Failed;
    case RrfListStatus::Unauthorized:
    case RrfListStatus::Busy:
    case RrfListStatus::HttpError:
    default:
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
        error = browse_error(_L("The folder could not be listed"), detail);
        return PrintHostBrowseResult::Failed;
    }
}

PrintHostBrowseResult Duet::make_directory(const std::string &storage, const std::string &dir, wxString &error,
                                           const std::atomic<bool> *cancel) const
{
    error.clear();
    bool connected = false;
    try
    {
        std::string path;
        if (!browse_path_valid(dir, path) || path.empty())
            return refuse_bad_path("folder creation", error);
        // A standalone transport known from an earlier call refuses an overlong path before connecting.
        if (m_browse_transport == ConnectionType::rrf && !PrintHostIO::path_fits_rrf(path))
            return refuse_long_rrf_path("folder creation", error);
        if (browse_cancelled(cancel))
            return cancelled_result(error);

        // Technical detail of a failed create, checked against a listing of the parent below.
        std::string failure_detail;
        {
            wxString connect_msg;
            std::string session_key;
            bool owned = false;
            const ConnectionType type = browse_open(connect_msg, session_key, owned);
            if (type == ConnectionType::error)
            {
                BOOST_LOG_TRIVIAL(error) << "Duet: folder creation: could not connect";
                DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
                error = browse_error(_L("Could not connect to the printer"), connect_msg);
                return PrintHostBrowseResult::Failed;
            }
            connected = true;
            // An own session ends before the parent is listed, which opens its own; a browse session stays.
            ScopeExit end_session(
                [this, type, owned]()
                {
                    if (owned)
                        browse_disconnect(type);
                });

            // The transport is known only now when no earlier call cached it.
            if (type == ConnectionType::rrf && !PrintHostIO::path_fits_rrf(path))
                return refuse_long_rrf_path("folder creation", error);
            if (browse_cancelled(cancel))
                return cancelled_result(error);

            if (type == ConnectionType::rrf)
            {
                // rr_mkdir answers 200 with {"err":0} on success; err 1 is also what an existing folder gets.
                Http http = Http::get(get_base_url() + "rr_mkdir?dir=" + rrf_dir_value(path) + "&" + timestamp_str());
                const PrintHostIO::HostReply reply = browse_request(http, std::string());
                BOOST_LOG_TRIVIAL(info) << "Duet: rr_mkdir GET: HTTP " << reply.status;
                if (reply.status == 200)
                {
                    const std::optional<int> err = get_err_code_from_body(reply.body);
                    if (!err)
                    {
                        // Ends as any other reply that is not JSON does in the catch below.
                        BOOST_LOG_TRIVIAL(error) << "Duet: folder creation: the rr_mkdir reply could not be parsed";
                        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
                        error = browse_error(_L("The printer's reply could not be read"), MALFORMED_REPLY);
                        return PrintHostBrowseResult::Failed;
                    }
                    if (*err == 0)
                        return PrintHostBrowseResult::Ok;
                    BOOST_LOG_TRIVIAL(warning) << "Duet: rr_mkdir GET: err " << *err;
                    failure_detail = "rr_mkdir: err " + std::to_string(*err);
                }
                else
                {
                    if (reply.status == 0)
                        BOOST_LOG_TRIVIAL(error) << "Duet: rr_mkdir GET failed: " << one_line(reply.transport_error);
                    failure_detail = "rr_mkdir: " + browse_error_detail(reply.transport_error, unsigned(reply.status));
                }
            }
            else
            {
                Http http = Http::put(get_base_url() + "machine/directory/gcodes/" + dsf_path(path, session_key));
                http.set_put_body(std::string());
                const PrintHostIO::HostReply reply = browse_request(http, session_key);
                BOOST_LOG_TRIVIAL(info) << "Duet: machine/directory PUT: HTTP " << reply.status;
                if (reply.status >= 200 && reply.status < 300)
                    return PrintHostBrowseResult::Ok;
                if (reply.status == 0)
                    BOOST_LOG_TRIVIAL(error)
                        << "Duet: machine/directory PUT failed: " << one_line(reply.transport_error);
                failure_detail = browse_error_detail(reply.transport_error, unsigned(reply.status));
            }
        }

        // The create failed; a folder of that name in the parent means it already existed.
        if (browse_cancelled(cancel))
            return cancelled_result(error);
        const size_t slash = path.rfind('/');
        const std::string parent = slash == std::string::npos ? std::string() : path.substr(0, slash);
        const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
        std::vector<PrintHostDirEntry> siblings;
        wxString list_error;
        const PrintHostBrowseResult listed = list_directory(storage, parent, siblings, list_error, cancel);
        if (listed == PrintHostBrowseResult::Ok &&
            std::any_of(siblings.begin(), siblings.end(),
                        [&name](const PrintHostDirEntry &entry) { return entry.is_dir && entry.name == name; }))
        {
            BOOST_LOG_TRIVIAL(info) << "Duet: folder creation failed but the folder is listed in its parent";
            DBG_COUNT_LOAD("PRINTHOST_MKDIR_EXISTS");
            return PrintHostBrowseResult::Ok;
        }
        if (browse_cancelled(cancel))
            return cancelled_result(error);
        BOOST_LOG_TRIVIAL(error) << "Duet: folder creation failed and the folder is not listed in its parent";
        DBG_COUNT_LOAD("PRINTHOST_MKDIR_FAIL");
        error = browse_error(_L("The folder could not be created"), failure_detail);
        return PrintHostBrowseResult::Failed;
    }
    catch (const pt::ptree_error &e)
    {
        // A reply that is not JSON.
        if (!connected)
            m_browse_transport.reset();
        BOOST_LOG_TRIVIAL(error) << "Duet: folder creation: the reply could not be parsed: " << e.what();
        DBG_COUNT_LOAD("PRINTHOST_LIST_DIR_FAIL");
        error = browse_error(_L("The printer's reply could not be read"), MALFORMED_REPLY);
        return PrintHostBrowseResult::Failed;
    }
}

PrintHostBrowseResult Duet::delete_entry(const std::string &storage, const std::string &path_in, bool is_directory,
                                         wxString &error, const std::atomic<bool> *cancel) const
{
    error.clear();
    bool connected = false;
    try
    {
        std::string path;
        if (!PrintHostIO::normalize_path(path_in, path))
            return refuse_bad_path("delete", error);
        // An all-slash path names the top folder as well.
        if (path.empty())
            return refuse_delete(error, _L("The top folder cannot be deleted"), "the path names the top folder");
        if (path != path_in)
            return refuse_bad_path("delete", error);
        // The standalone board truncates a long name and would delete another entry.
        if (m_browse_transport == ConnectionType::rrf && !PrintHostIO::path_fits_rrf(path))
            return refuse_delete(error, _L("The path is too long for the printer"),
                                 "the path is longer than the board's path buffer");
        if (browse_cancelled(cancel))
            return cancelled_result(error);

        // Set when a standalone err 1 leaves it to a listing of the parent to decide.
        std::string failure_detail;
        {
            wxString connect_msg;
            std::string session_key;
            bool owned = false;
            const ConnectionType type = browse_open(connect_msg, session_key, owned);
            if (type == ConnectionType::error)
            {
                BOOST_LOG_TRIVIAL(error) << "Duet: delete: could not connect";
                return delete_failed(error, browse_error(_L("Could not connect to the printer"), connect_msg));
            }
            connected = true;
            bool session_open = true;
            // An own session ends before the parent is listed, which opens its own; a browse session stays.
            ScopeExit end_session(
                [this, type, owned, &session_open]()
                {
                    if (owned && session_open)
                        browse_disconnect(type);
                });

            // The transport is known only now when no earlier call cached it.
            if (type == ConnectionType::rrf && !PrintHostIO::path_fits_rrf(path))
                return refuse_delete(error, _L("The path is too long for the printer"),
                                     "the path is longer than the board's path buffer");
            if (browse_cancelled(cancel))
                return cancelled_result(error);

            const std::optional<PrintHostBrowseResult> result = delete_entry_request(type, session_key, path,
                                                                                     is_directory, error, cancel,
                                                                                     session_open, failure_detail);
            if (result)
                return *result;
        }

        // A folder's standalone err 1 (a file's is decided by rr_fileinfo above): the folder gone from its
        // parent's listing is NotFound, still there is Failed.
        if (browse_cancelled(cancel))
            return cancelled_result(error);
        const size_t slash = path.rfind('/');
        const std::string parent = slash == std::string::npos ? std::string() : path.substr(0, slash);
        const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
        std::vector<PrintHostDirEntry> siblings;
        wxString list_error;
        const PrintHostBrowseResult listed = list_directory(storage, parent, siblings, list_error, cancel);
        const bool present = listed == PrintHostBrowseResult::Ok &&
                             std::any_of(siblings.begin(), siblings.end(), [&name](const PrintHostDirEntry &entry)
                                         { return entry.is_dir && entry.name == name; });
        if (listed == PrintHostBrowseResult::NotFound || (listed == PrintHostBrowseResult::Ok && !present))
            return delete_not_found(error);
        if (present)
        {
            BOOST_LOG_TRIVIAL(error) << "Duet: delete failed and the folder is still listed in its parent";
            return delete_failed(error, browse_error(_L("The folder could not be deleted; it may hold hidden entries "
                                                        "or a file the printer has open"),
                                                     failure_detail));
        }
        if (browse_cancelled(cancel))
            return cancelled_result(error);
        // The parent could not be listed, so whether the folder is gone is not known; the detail line is
        // the listing's (endpoint and status).
        const int newline = list_error.Find('\n');
        const wxString list_detail = newline == wxNOT_FOUND ? wxString() : list_error.Mid(newline + 1);
        BOOST_LOG_TRIVIAL(error) << "Duet: delete failed and its parent could not be listed: "
                                 << one_line(list_detail.ToUTF8().data());
        return delete_failed(
            error, browse_error(_L("The folder could not be deleted; the printer did not confirm whether it is gone"),
                                list_detail.empty() ? wxString("the parent folder could not be listed") : list_detail));
    }
    catch (const pt::ptree_error &e)
    {
        // A reply that is not JSON.
        if (!connected)
            m_browse_transport.reset();
        BOOST_LOG_TRIVIAL(error) << "Duet: delete: the reply could not be parsed: " << e.what();
        return delete_failed(error, browse_error(_L("The printer's reply could not be read"), MALFORMED_REPLY));
    }
}

Duet::RrfFileState Duet::rrf_file_state(const std::string &path, const std::atomic<bool> *cancel, bool &session_open,
                                        std::string &detail) const
{
    // The reply is a few hundred bytes, so a board too short of buffers to send a listing still sends
    // it: err 0 is a file that opens for reading at that path, err 1 is none (or a folder there).
    const PrintHostIO::HostReply info = rrf_browse_request(
        [this, &path]() { return get_base_url() + "rr_fileinfo?name=" + rrf_dir_value(path) + "&" + timestamp_str(); },
        "rr_fileinfo", cancel, session_open);
    if (info.status == 503 && browse_cancelled(cancel))
        return RrfFileState::Cancelled;
    if (info.status != 200)
    {
        if (info.status == 0)
            BOOST_LOG_TRIVIAL(error) << "Duet: rr_fileinfo GET failed: " << one_line(info.transport_error);
        detail = "rr_fileinfo: " + rrf_reply_detail(info);
        return RrfFileState::Unknown;
    }
    const std::optional<int> err = rrf_err_code(info.body);
    if (err == 0)
        return RrfFileState::Present;
    if (err == 1)
        return RrfFileState::Absent;
    detail = err ? "rr_fileinfo: err " + std::to_string(*err) : "rr_fileinfo: " + MALFORMED_REPLY;
    return RrfFileState::Unknown;
}

std::optional<PrintHostBrowseResult> Duet::delete_entry_request(ConnectionType type, const std::string &session_key,
                                                                const std::string &path, bool is_directory,
                                                                wxString &error, const std::atomic<bool> *cancel,
                                                                bool &session_open, std::string &failure_detail) const
{
    const wxString could_not = is_directory ? _L("The folder could not be deleted")
                                            : _L("The file could not be deleted");
    if (type == ConnectionType::rrf)
    {
        const wxString unconfirmed = _L(
            "The file could not be deleted; the printer did not confirm whether it is gone");
        // A file is looked up before it is deleted, so a file that is gone sends no rr_delete and the board
        // posts no "Failed to delete" message to every client. It costs one small request per file: a
        // folder walk on the standalone transport takes about twice as long.
        if (!is_directory)
        {
            std::string detail;
            switch (rrf_file_state(path, cancel, session_open, detail))
            {
            case RrfFileState::Absent:
                return delete_not_found(error);
            case RrfFileState::Cancelled:
                return cancelled_result(error);
            case RrfFileState::Unknown:
                BOOST_LOG_TRIVIAL(error) << "Duet: delete not sent: rr_fileinfo did not say whether the file is there";
                return delete_failed(error, browse_error(unconfirmed, detail));
            case RrfFileState::Present:
                break;
            }
        }

        // Never recursive: the firmware's recursion is broken for nested folders on 3.5.0 to 3.6.3.
        const PrintHostIO::HostReply reply = rrf_browse_request(
            [this, &path]()
            { return get_base_url() + "rr_delete?name=" + rrf_dir_value(path) + "&" + timestamp_str(); }, "rr_delete",
            cancel, session_open);
        if (reply.status != 200)
        {
            // A cancel during the 503 retries ends the call as cancelled.
            if (reply.status == 503 && browse_cancelled(cancel))
                return cancelled_result(error);
            if (reply.status == 0)
                BOOST_LOG_TRIVIAL(error) << "Duet: rr_delete GET failed: " << one_line(reply.transport_error);
            return delete_failed(error, browse_error(could_not, "rr_delete: " + rrf_reply_detail(reply)));
        }
        // Only an err of 0 proves the delete; a reply without one proves nothing.
        const std::optional<int> err = rrf_err_code(reply.body);
        if (!err)
        {
            BOOST_LOG_TRIVIAL(error) << "Duet: rr_delete GET: the reply is not JSON with an err";
            return delete_failed(error, browse_error(_L("The printer's reply could not be read"), MALFORMED_REPLY));
        }
        if (*err == 0)
            return PrintHostBrowseResult::Ok;
        BOOST_LOG_TRIVIAL(warning) << "Duet: rr_delete GET: err " << *err;
        failure_detail = "rr_delete: err " + std::to_string(*err);
        // rr_fileinfo cannot tell a folder; a folder is decided by a listing of its parent.
        if (is_directory)
            return std::nullopt;

        // err says nothing more: the file vanished between the lookup and the delete, or the board
        // refuses to delete it. It is looked up again.
        std::string detail;
        switch (rrf_file_state(path, cancel, session_open, detail))
        {
        case RrfFileState::Absent:
            return delete_not_found(error);
        case RrfFileState::Cancelled:
            return cancelled_result(error);
        case RrfFileState::Present:
            BOOST_LOG_TRIVIAL(error) << "Duet: delete failed and rr_fileinfo still finds the file";
            return delete_failed(error, browse_error(_L("The file could not be deleted; the printer may have it open"),
                                                     failure_detail));
        case RrfFileState::Unknown:
        default:
            BOOST_LOG_TRIVIAL(error) << "Duet: delete failed and rr_fileinfo did not say whether the file is there";
            return delete_failed(error, browse_error(unconfirmed, detail));
        }
    }

    Http http = Http::del(get_base_url() + "machine/file/gcodes/" + dsf_path(path, session_key));
    const PrintHostIO::HostReply reply = browse_request(http, session_key);
    BOOST_LOG_TRIVIAL(info) << "Duet: machine/file DELETE: HTTP " << reply.status;
    // Never the reply body: a 404 echoes the path and a 500 carries the server's file path.
    const std::string detail = "machine/file DELETE: " +
                               browse_error_detail(reply.transport_error, unsigned(reply.status));
    if (reply.status == 204)
        return PrintHostBrowseResult::Ok;
    if (reply.status == 404)
        return delete_not_found(error);
    // DSF answers a delete with 204 only; another 2xx came from something else and proves nothing.
    if (reply.status >= 200 && reply.status < 300)
    {
        BOOST_LOG_TRIVIAL(error) << "Duet: machine/file DELETE: a success other than 204";
        return delete_failed(error, browse_error(_L("The printer's reply could not be handled"), detail));
    }
    if (reply.status == 500)
        return delete_failed(error, browse_error(is_directory ? _L("The folder is not empty")
                                                              : _L("The file could not be deleted"),
                                                 detail));
    if (reply.status == 0)
        BOOST_LOG_TRIVIAL(error) << "Duet: machine/file DELETE failed: " << one_line(reply.transport_error);
    return delete_failed(error, browse_error(could_not, detail));
}

PrintHostBrowseResult Duet::job_file(const std::string & /*storage*/, std::string &path, wxString &error,
                                     const std::atomic<bool> *cancel) const
{
    path.clear();
    error.clear();
#ifdef PREFLIGHT_TEST_HOOKS
    if (test_hook_on("PREFLIGHT_PRINTHOST_JOB_FILE_FAIL"))
        return job_file_unknown(error,
                                browse_error(_L("The printer's reply could not be read"), std::string("test hook")),
                                "test hook");
#endif
    bool connected = false;
    try
    {
        if (browse_cancelled(cancel))
            return cancelled_result(error);

        wxString connect_msg;
        std::string session_key;
        bool owned = false;
        const ConnectionType type = browse_open(connect_msg, session_key, owned);
        if (type == ConnectionType::error)
            return job_file_unknown(error, browse_error(_L("Could not connect to the printer"), connect_msg),
                                    "could not connect");
        connected = true;
        bool session_open = true;
        ScopeExit end_session(
            [this, type, owned, &session_open]()
            {
                if (owned && session_open)
                    browse_disconnect(type);
            });
        if (browse_cancelled(cancel))
            return cancelled_result(error);

        // Standalone: one key of the object model, {"key":..,"flags":..,"result":null or "0:/gcodes/.."}.
        // DSF: the whole object model, whose job.file.fileName is null or "0:/gcodes/..".
        const bool dsf = type == ConnectionType::dsf;
        const std::string endpoint = dsf ? "machine/status" : "rr_model";
        PrintHostIO::HostReply reply;
        if (dsf)
        {
            Http http = Http::get(get_base_url() + "machine/status");
            reply = browse_request(http, session_key);
            BOOST_LOG_TRIVIAL(info) << "Duet: machine/status GET: HTTP " << reply.status;
        }
        else
        {
            reply = rrf_browse_request([this]() { return get_base_url() + "rr_model?key=job.file.fileName"; },
                                       "rr_model", cancel, session_open);
        }
        if (reply.status != 200)
        {
            if (!dsf && reply.status == 503 && browse_cancelled(cancel))
                return cancelled_result(error);
            const std::string detail = endpoint + ": " +
                                       (dsf ? browse_error_detail(reply.transport_error, unsigned(reply.status))
                                            : rrf_reply_detail(reply));
            return job_file_unknown(error, browse_error(_L("The printer's reply could not be read"), detail), detail);
        }

        pt::ptree root;
        read_json_bounded(reply.body, root);
        // A missing key is unreadable, never idle: idle is a key whose value is null.
        const boost::optional<pt::ptree &> name = root.get_child_optional(dsf ? "job.file.fileName" : "result");
        if (!name || !name->empty())
        {
            const std::string detail = endpoint + ": " + (dsf ? "no job.file.fileName" : "no result");
            return job_file_unknown(error, browse_error(_L("The printer's reply could not be read"), detail), detail);
        }
        // The same reply names the DSF version.
        if (dsf)
            resolve_dsf_decoding_from(root);

        // A JSON null reads as the text "null"; a printed file is always a full path, never that text.
        const std::string value = name->data();
        if (value.empty() || value == "null")
            return PrintHostBrowseResult::Ok;
        const std::optional<std::string> relative = PrintHostIO::strip_gcodes_prefix(value);
        if (!relative)
        {
            BOOST_LOG_TRIVIAL(info) << "Duet: the printer prints a file outside the upload root";
            return PrintHostBrowseResult::Ok;
        }
        std::string normalized;
        if (!PrintHostIO::normalize_path(*relative, normalized) || normalized.empty())
        {
            const std::string detail = endpoint + ": the printed file's path is not valid";
            return job_file_unknown(error, browse_error(_L("The printer's reply could not be read"), detail), detail);
        }
        BOOST_LOG_TRIVIAL(info) << "Duet: the printer prints a file below the upload root";
        path = std::move(normalized);
        return PrintHostBrowseResult::Ok;
    }
    catch (const pt::ptree_error &e)
    {
        // A reply that is not JSON.
        if (!connected)
            m_browse_transport.reset();
        return job_file_unknown(error, browse_error(_L("The printer's reply could not be read"), MALFORMED_REPLY),
                                e.what());
    }
}

bool Duet::names_ignore_case() const
{
    // The open session's transport is the one job_file used; otherwise the last browse connect's
    const std::optional<ConnectionType> type = m_session ? std::optional<ConnectionType>(m_session->type)
                                                         : m_browse_transport;
    return !type || *type != ConnectionType::dsf;
}

// Check if the file already exists on the Duet before uploading
bool Duet::file_exists(const boost::filesystem::path &upload_path, wxString &error) const
{
    auto connectionType = ConnectionType::error;
    try
    {
        wxString connect_msg;
        connectionType = connect(connect_msg);
        if (connectionType == ConnectionType::error)
            return false; // Can't connect, let the upload attempt handle the error

        bool exists = false;
        bool dsf = (connectionType == ConnectionType::dsf);
        auto filename = upload_path.string();

        // The DSF path is encoded for the server's decoding; the standalone query keeps its encoding.
        auto url = dsf ? (boost::format("%1%machine/fileinfo/gcodes/%2%") % get_base_url() %
                          dsf_path(filename, DSKY::into_u8(connect_msg)))
                             .str()
                       : (boost::format("%1%rr_fileinfo?name=0:/gcodes/%2%&%3%") % get_base_url() %
                          Http::url_encode(filename) % timestamp_str())
                             .str();

        auto http = Http::get(std::move(url));
        if (dsf && !connect_msg.empty())
            http.header("X-Session-Key", DSKY::into_u8(connect_msg));

        http.on_complete(
                [&](std::string body, unsigned status)
                {
                    if (dsf)
                    {
                        // DSF returns 200 with file info if file exists (404 goes to on_error)
                        exists = true;
                    }
                    else
                    {
                        // RRF always returns 200, so check the err code in the body (0 = success = file exists)
                        const std::optional<int> err = get_err_code_from_body(body);
                        if (!err)
                        {
                            // A reply that is not JSON proves nothing, so the file may exist and the question is asked.
                            BOOST_LOG_TRIVIAL(error) << "Duet: file existence check: the reply could not be parsed";
                            DBG_COUNT("PRINTHOST_FILE_EXISTS_UNKNOWN");
                        }
                        exists = !err || *err == 0;
                    }
                })
            .on_error(
                [&](std::string, std::string, unsigned status)
                {
                    // Only a 404 proves absence; any other failure leaves the question open, and an
                    // open question must not turn into a silent overwrite.
                    exists = status != 404;
                    if (exists)
                        DBG_COUNT("PRINTHOST_FILE_EXISTS_UNKNOWN");
                })
            .perform_sync();

        disconnect(connectionType);
        return exists;
    }
    catch (const pt::ptree_error &e)
    {
        // A reply that is not JSON proves nothing, so the file may exist and the question is asked.
        BOOST_LOG_TRIVIAL(error) << "Duet: file existence check: the reply could not be parsed: " << e.what();
        DBG_COUNT("PRINTHOST_FILE_EXISTS_UNKNOWN");
        try
        {
            disconnect(connectionType);
        }
        catch (const std::exception &)
        {
            // The session times out on the printer by itself.
        }
        return true;
    }
}

std::string Duet::get_upload_url(const std::string &filename, ConnectionType connectionType) const
{
    assert(connectionType != ConnectionType::error);

    if (connectionType == ConnectionType::dsf)
    {
        // Encoded per segment, and twice for a server that decodes twice (the default while unread).
        return (boost::format("%1%machine/file/gcodes/%2%") % get_base_url() %
                PrintHostIO::dsf_encode_path(filename, m_dsf_decodes_twice.value_or(true)))
            .str();
    }
    else
    {
        return (boost::format("%1%rr_upload?name=0:/gcodes/%2%&%3%") % get_base_url() % Http::url_encode(filename) %
                timestamp_str())
            .str();
    }
}

std::string Duet::get_connect_url(const bool dsfUrl) const
{
    if (dsfUrl)
    {
        return (boost::format("%1%machine/connect?password=%2%") % get_base_url() %
                (password.empty() ? "reprap" : escape_string(password)))
            .str();
    }
    else
    {
        return (boost::format("%1%rr_connect?password=%2%&%3%") % get_base_url() %
                (password.empty() ? "reprap" : escape_string(password)) % timestamp_str())
            .str();
    }
}

std::string Duet::get_base_url() const
{
    if (host.find("http://") == 0 || host.find("https://") == 0)
    {
        if (host.back() == '/')
        {
            return host;
        }
        else
        {
            return (boost::format("%1%/") % host).str();
        }
    }
    else
    {
        return (boost::format("http://%1%/") % host).str();
    }
}

std::string Duet::timestamp_str() const
{
    enum
    {
        BUFFER_SIZE = 32
    };

    auto t = std::time(nullptr);
    auto tm = *std::localtime(&t);

    char buffer[BUFFER_SIZE];
    std::strftime(buffer, BUFFER_SIZE, "time=%Y-%m-%dT%H:%M:%S", &tm);

    return std::string(buffer);
}

bool Duet::start_print(wxString &msg, const std::string &filename, ConnectionType connectionType,
                       bool simulationMode) const
{
    assert(connectionType != ConnectionType::error);

    bool res = false;
    bool dsf = (connectionType == ConnectionType::dsf);

    auto url = dsf ? (boost::format("%1%machine/code") % get_base_url()).str()
                   : (boost::format(simulationMode ? "%1%rr_gcode?gcode=M37%%20P\"0:/gcodes/%2%\""
                                                   : "%1%rr_gcode?gcode=M32%%20\"0:/gcodes/%2%\"") %
                      get_base_url() % Http::url_encode(filename))
                         .str();

    auto http = (dsf ? Http::post(std::move(url)) : Http::get(std::move(url)));
    if (dsf)
    {
        http.set_post_body(
            (boost::format(simulationMode ? "M37 P\"0:/gcodes/%1%\"" : "M32 \"0:/gcodes/%1%\"") % filename).str());
    }
    http.on_error(
            [&](std::string body, std::string error, unsigned status)
            {
                BOOST_LOG_TRIVIAL(error) << boost::format("Duet: Error starting print: %1%, HTTP %2%, body: `%3%`") %
                                                error % status % body;
                msg = format_error(body, error, status);
            })
        .on_complete(
            [&](std::string body, unsigned)
            {
                BOOST_LOG_TRIVIAL(debug) << boost::format("Duet: Got: %1%") % body;
                res = true;
            })
        .perform_sync();

    return res;
}

std::optional<int> Duet::get_err_code_from_body(const std::string &body) const
{
    pt::ptree root;
    try
    {
        read_json_bounded(body, root);
    }
    catch (const pt::ptree_error &)
    {
        // A web server that is not a Duet answers with a page instead of JSON.
        return std::nullopt;
    }
    return root.get<int>("err", 0);
}

bool Duet::send_gcode(const std::string &gcode, std::string &response, wxString &error_msg,
                      ConnectionType connectionType, const std::string &session_key) const
{
    if (connectionType == ConnectionType::error)
    {
        error_msg = _L("Not connected to printer");
        return false;
    }

    bool success = false;
    bool dsf = (connectionType == ConnectionType::dsf);

    // For standalone RRF, drain any stale replies from the rr_reply queue
    // before sending the command. The queue is shared with all HTTP clients (e.g. DWC)
    // and may contain leftover responses from retries or other sessions.
    if (!dsf)
    {
        auto drain_url = (boost::format("%1%rr_reply") % get_base_url()).str();
        for (int drain = 0; drain < 5; ++drain)
        {
            bool had_content = false;
            Http::get(drain_url)
                .on_complete([&](std::string body, unsigned) { had_content = !body.empty(); })
                .on_error([](std::string, std::string, unsigned) {})
                .perform_sync();
            if (!had_content)
                break;
        }
    }

    // Build URL based on connection type
    auto url = dsf ? (boost::format("%1%machine/code") % get_base_url()).str()
                   : (boost::format("%1%rr_gcode?gcode=%2%") % get_base_url() % Http::url_encode(gcode)).str();

    auto http = dsf ? Http::post(std::move(url)) : Http::get(std::move(url));

    if (dsf)
    {
        http.set_post_body(gcode);
        // Pass the session key for authenticated DSF installations
        if (!session_key.empty())
            http.header("X-Session-Key", session_key);
    }

    http.on_error(
            [&](std::string body, std::string error, unsigned status)
            {
                BOOST_LOG_TRIVIAL(error) << boost::format(
                                                "Duet: Error sending gcode '%1%': %2%, HTTP %3%, body: `%4%`") %
                                                gcode % error % status % body;
                error_msg = format_error(body, error, status);
            })
        .on_complete(
            [&](std::string body, unsigned)
            {
                BOOST_LOG_TRIVIAL(debug) << boost::format("Duet: GCode '%1%' response: %2%") % gcode % body;
                if (dsf)
                {
                    // DSF returns the G-code reply text inline
                    response = body;
                }
                success = true;
            })
        .perform_sync();

    // For standalone RRF, rr_gcode returns only {"buff": N} (buffer status).
    // The G-code reply text must be fetched separately via GET /rr_reply.
    if (success && !dsf)
    {
        // Wait for firmware to process the command and buffer the reply
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        auto reply_url = (boost::format("%1%rr_reply") % get_base_url()).str();
        auto reply_http = Http::get(std::move(reply_url));
        reply_http
            .on_error(
                [&](std::string body, std::string error, unsigned status)
                {
                    BOOST_LOG_TRIVIAL(error)
                        << boost::format("Duet: Error fetching rr_reply for '%1%': %2%, HTTP %3%") % gcode % error %
                               status;
                })
            .on_complete(
                [&](std::string body, unsigned)
                {
                    BOOST_LOG_TRIVIAL(debug) << boost::format("Duet: rr_reply for '%1%': %2%") % gcode % body;
                    response = body;
                })
            .perform_sync();
    }

    return success;
}

// Parse M-code response and reconstruct the command
// Example input: "Maximum jerk rates (mm/min): X: 600.0, Y: 600.0, Z: 600.0, E: 3600.0, jerk policy: 1"
// Example output: "M566 X600 Y600 Z600 E3600 P1"
std::string Duet::parse_mcode_response(const std::string &response, const std::string &mcode) const
{
    // RRF returns responses in different formats depending on the command
    // We need to parse the text response and reconstruct the M-code

    std::string result;

    if (mcode == "M566")
    {
        // Validate response is actually from M566 - standalone rr_reply queue can return
        // stale responses from other commands due to race conditions with DWC or retries
        if (response.find("jerk") == std::string::npos)
            return result;

        // Parse: "Maximum jerk rates (mm/min): X: 600.0, Y: 600.0, Z: 600.0, E: 3600.0, jerk policy: 1"
        // Or DSF JSON response
        float x = 0, y = 0, z = 0, e = 0;
        int policy = 0;

        // Try to parse axis values (returns 0 if axis is missing or has no numeric value,
        // e.g. "E:," when no extruder is defined)
        auto parse_axis = [&response](const std::string &axis) -> float
        {
            std::string pattern = axis + ": ";
            size_t pos = response.find(pattern);
            if (pos != std::string::npos)
            {
                pos += pattern.length();
                try
                {
                    return std::stof(response.substr(pos));
                }
                catch (...)
                {
                    return 0;
                }
            }
            // Also try format "X600" without colon
            pattern = axis;
            pos = response.find(pattern);
            if (pos != std::string::npos && pos + 1 < response.length())
            {
                char next = response[pos + 1];
                if (next == ':' || next == ' ' || std::isdigit(next))
                {
                    pos++;
                    while (pos < response.length() && (response[pos] == ':' || response[pos] == ' '))
                        pos++;
                    if (pos < response.length())
                    {
                        try
                        {
                            return std::stof(response.substr(pos));
                        }
                        catch (...)
                        {
                            return 0;
                        }
                    }
                }
            }
            return 0;
        };

        x = parse_axis("X");
        y = parse_axis("Y");
        z = parse_axis("Z");
        e = parse_axis("E");

        // Parse jerk policy
        size_t policy_pos = response.find("jerk policy:");
        if (policy_pos == std::string::npos)
            policy_pos = response.find("policy:");
        if (policy_pos == std::string::npos)
            policy_pos = response.find("P");
        if (policy_pos != std::string::npos)
        {
            size_t num_start = response.find_first_of("0123456789", policy_pos);
            if (num_start != std::string::npos)
            {
                policy = std::stoi(response.substr(num_start));
            }
        }

        if (x > 0 || y > 0 || z > 0 || e > 0)
        {
            result = (boost::format("M566 X%.0f Y%.0f Z%.0f E%.0f P%d") % x % y % z % e % policy).str();
        }
    }
    else if (mcode == "M201")
    {
        // Validate response is actually from M201 (plural "Accelerations", not M204's singular "acceleration")
        if (response.find("ccelerations") == std::string::npos)
            return result;

        // Parse: "Accelerations (mm/s^2): X: 6000.0, Y: 6000.0, Z: 1200.0, E: 6000.0"
        float x = 0, y = 0, z = 0, e = 0;

        auto parse_axis = [&response](const std::string &axis) -> float
        {
            std::string pattern = axis + ": ";
            size_t pos = response.find(pattern);
            if (pos != std::string::npos)
            {
                pos += pattern.length();
                try
                {
                    return std::stof(response.substr(pos));
                }
                catch (...)
                {
                    return 0;
                }
            }
            return 0;
        };

        x = parse_axis("X");
        y = parse_axis("Y");
        z = parse_axis("Z");
        e = parse_axis("E");

        if (x > 0 || y > 0 || z > 0 || e > 0)
        {
            result = (boost::format("M201 X%.0f Y%.0f Z%.0f E%.0f") % x % y % z % e).str();
        }
    }
    else if (mcode == "M203")
    {
        // Validate response is actually from M203
        if (response.find("speed") == std::string::npos && response.find("Speed") == std::string::npos)
            return result;

        // Parse: "Maximum speeds (mm/min): X: 24000.0, Y: 24000.0, Z: 3000.0, E: 6000.0"
        float x = 0, y = 0, z = 0, e = 0;

        auto parse_axis = [&response](const std::string &axis) -> float
        {
            std::string pattern = axis + ": ";
            size_t pos = response.find(pattern);
            if (pos != std::string::npos)
            {
                pos += pattern.length();
                try
                {
                    return std::stof(response.substr(pos));
                }
                catch (...)
                {
                    return 0;
                }
            }
            return 0;
        };

        x = parse_axis("X");
        y = parse_axis("Y");
        z = parse_axis("Z");
        e = parse_axis("E");

        if (x > 0 || y > 0 || z > 0 || e > 0)
        {
            result = (boost::format("M203 X%.0f Y%.0f Z%.0f E%.0f") % x % y % z % e).str();
        }
    }
    else if (mcode == "M204")
    {
        // Parse: "Maximum printing acceleration 600.0, maximum travel acceleration 6000.0 mm/sec^2"
        float p = 0, t = 0;

        // Look for "printing acceleration" followed by a number
        size_t print_pos = response.find("printing acceleration");
        if (print_pos != std::string::npos)
        {
            size_t num_start = print_pos + strlen("printing acceleration");
            while (num_start < response.length() && !std::isdigit(response[num_start]) && response[num_start] != '-')
                num_start++;
            if (num_start < response.length())
            {
                try
                {
                    p = std::stof(response.substr(num_start));
                }
                catch (...)
                {
                }
            }
        }

        // Look for "travel acceleration" followed by a number
        size_t travel_pos = response.find("travel acceleration");
        if (travel_pos != std::string::npos)
        {
            size_t num_start = travel_pos + strlen("travel acceleration");
            while (num_start < response.length() && !std::isdigit(response[num_start]) && response[num_start] != '-')
                num_start++;
            if (num_start < response.length())
            {
                try
                {
                    t = std::stof(response.substr(num_start));
                }
                catch (...)
                {
                }
            }
        }

        if (p > 0 || t > 0)
        {
            result = (boost::format("M204 P%.0f T%.0f") % p % t).str();
        }
    }
    else if (mcode == "M207")
    {
        // Parse: "Tool 0 retract/reprime: length 0.80/0.75mm, speed 75.0/75.0mm/sec, Z hop 1.00mm"
        // M207 is optional - may not be configured
        float s = 0, r = 0, f = 0, t = 0, z = 0;
        bool has_values = false;

        // Helper to extract number at position
        auto extract_number = [](const std::string &str, size_t start) -> float
        {
            while (start < str.length() && !std::isdigit(str[start]) && str[start] != '-' && str[start] != '.')
                start++;
            if (start < str.length())
            {
                try
                {
                    return std::stof(str.substr(start));
                }
                catch (...)
                {
                }
            }
            return 0;
        };

        // Parse "length X.XX/Y.YYmm" - X is retract length (S), Y is reprime length
        // R (extra restart) = reprime - retract
        size_t length_pos = response.find("length");
        if (length_pos != std::string::npos)
        {
            size_t num_start = length_pos + strlen("length");
            float retract_len = extract_number(response, num_start);

            // Find the slash to get reprime length
            size_t slash_pos = response.find('/', num_start);
            float reprime_len = retract_len; // Default to same if not found
            if (slash_pos != std::string::npos && slash_pos < response.find("mm", num_start))
            {
                reprime_len = extract_number(response, slash_pos + 1);
            }

            s = retract_len;
            r = reprime_len - retract_len; // Extra restart length
            has_values = true;
        }

        // Parse "speed X.XX/Y.YYmm/sec" - X is retract speed, Y is reprime speed (in mm/sec)
        // Need to convert to mm/min for M207 command
        size_t speed_pos = response.find("speed");
        if (speed_pos != std::string::npos)
        {
            size_t num_start = speed_pos + strlen("speed");
            float retract_speed = extract_number(response, num_start);

            // Find the slash to get reprime speed
            size_t slash_pos = response.find('/', num_start);
            float reprime_speed = retract_speed; // Default to same if not found
            if (slash_pos != std::string::npos)
            {
                // Make sure we're still in the speed section (before next comma)
                size_t comma_pos = response.find(',', num_start);
                if (comma_pos == std::string::npos || slash_pos < comma_pos)
                {
                    reprime_speed = extract_number(response, slash_pos + 1);
                }
            }

            // Convert mm/sec to mm/min
            f = retract_speed * 60.0f;
            t = reprime_speed * 60.0f;
            has_values = true;
        }

        // Parse "Z hop X.XXmm"
        size_t zhop_pos = response.find("Z hop");
        if (zhop_pos != std::string::npos)
        {
            z = extract_number(response, zhop_pos + strlen("Z hop"));
            has_values = true;
        }

        if (has_values)
        {
            result = (boost::format("M207 S%.2f R%.2f F%.0f T%.0f Z%.2f") % s % r % f % t % z).str();
        }
    }

    return result;
}

bool Duet::get_machine_limits(wxString &msg, MachineLimitsResult &result) const
{
    // Connect to printer
    wxString connect_msg;
    auto connectionType = connect(connect_msg);
    if (connectionType == ConnectionType::error)
    {
        msg = connect_msg;
        return false;
    }

    bool success = true;
    bool dsf = (connectionType == ConnectionType::dsf);
    std::string response;
    wxString error;

    // Extract the session key for DSF authentication
    std::string session_key = dsf ? DSKY::into_u8(connect_msg) : std::string();

    // For standalone RRF, rr_reply can return stale or wrong data because of races
    // with other HTTP clients (e.g. Duet Web Control). Each query is retried up to 3 times,
    // validating the response via parse_mcode_response(). DSF returns replies inline, so no retry.
    const int max_attempts = dsf ? 1 : 3;

    // Send M566 (jerk) - required
    for (int attempt = 0; attempt < max_attempts; ++attempt)
    {
        if (send_gcode("M566", response, error, connectionType, session_key))
        {
            result.m566 = parse_mcode_response(response, "M566");
            if (!result.m566.empty())
                break;
        }
        else
        {
            success = false;
            break; // Connection error, don't retry
        }
    }

    // Send M201 (max acceleration) - required
    for (int attempt = 0; attempt < max_attempts; ++attempt)
    {
        if (send_gcode("M201", response, error, connectionType, session_key))
        {
            result.m201 = parse_mcode_response(response, "M201");
            if (!result.m201.empty())
                break;
        }
        else
        {
            success = false;
            break;
        }
    }

    // Send M203 (max feedrate) - required
    for (int attempt = 0; attempt < max_attempts; ++attempt)
    {
        if (send_gcode("M203", response, error, connectionType, session_key))
        {
            result.m203 = parse_mcode_response(response, "M203");
            if (!result.m203.empty())
                break;
        }
        else
        {
            success = false;
            break;
        }
    }

    // Send M204 (print/travel acceleration) - optional
    for (int attempt = 0; attempt < max_attempts; ++attempt)
    {
        if (send_gcode("M204", response, error, connectionType, session_key))
        {
            result.m204 = parse_mcode_response(response, "M204");
            if (!result.m204.empty())
                break;
        }
        else
            break;
    }

    // Send M207 (firmware retraction) - optional
    for (int attempt = 0; attempt < max_attempts; ++attempt)
    {
        if (send_gcode("M207", response, error, connectionType, session_key))
        {
            result.m207 = parse_mcode_response(response, "M207");
            if (!result.m207.empty())
                break;
        }
        else
            break;
    }

    disconnect(connectionType);

    if (!success)
    {
        msg = _L("Failed to retrieve some machine limits from printer. Check connection and try again.");
    }
    else if (result.m566.empty() && result.m201.empty() && result.m203.empty())
    {
        msg = _L("Could not parse machine limits response. The printer may not support this feature.");
        success = false;
    }

    return success;
}

} // namespace Luminary
