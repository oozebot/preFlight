///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 David Kocík @kocikdav, Lukáš Matěna @lukasmatena, Vojtěch Bubník @bubnikv, Tomáš Mészáros @tamasmeszaros, Oleksandra Iushchenko @YuSanka, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2020 Manuel Coenen
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "Http.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>
#include <deque>
#include <sstream>
#include <exception>
#include <random>
#include <boost/filesystem/fstream.hpp> // IWYU pragma: keep
#include <boost/filesystem/path.hpp>
#include <boost/filesystem.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>

#include <curl/curl.h>

#ifdef OPENSSL_CERT_OVERRIDE
#include <openssl/x509.h>
#endif

#include <luminary/core/Prelude.hpp>
#include <luminary/platform/concurrency/Thread.hpp>
#include <luminary/platform/process/Process.hpp>
#include <DSKY/GUI/I18N.hpp>
#include <DSKY/GUI/format.hpp>

namespace fs = boost::filesystem;

namespace Luminary
{

// Private

struct CurlGlobalInit
{
    static std::unique_ptr<CurlGlobalInit> instance;
    std::string message;

    CurlGlobalInit()
    {
#ifdef OPENSSL_CERT_OVERRIDE // defined if PREFLIGHT_STATIC=ON

        // Look for a set of distro specific directories. Don't change the
        // order: https://bugzilla.redhat.com/show_bug.cgi?id=1053882
        static const char *CA_BUNDLES[] = {
            "/etc/pki/tls/certs/ca-bundle.crt",   // Fedora/RHEL 6
            "/etc/ssl/certs/ca-certificates.crt", // Debian/Ubuntu/Gentoo etc.
            "/usr/share/ssl/certs/ca-bundle.crt",
            "/usr/local/share/certs/ca-root-nss.crt", // FreeBSD
            "/etc/ssl/cert.pem",
            "/etc/ssl/ca-bundle.pem" // OpenSUSE Tumbleweed
        };

        namespace fs = boost::filesystem;
        // Env var name for the OpenSSL CA bundle (SSL_CERT_FILE nomally)
        const char *const SSL_CA_FILE = X509_get_default_cert_file_env();
        const char *ssl_cafile = ::getenv(SSL_CA_FILE);

        if (!ssl_cafile)
            ssl_cafile = X509_get_default_cert_file();

        int replace = true;
        if (!ssl_cafile || !fs::exists(fs::path(ssl_cafile)))
        {
            const char *bundle = nullptr;
            for (const char *b : CA_BUNDLES)
            {
                if (fs::exists(fs::path(b)))
                {
                    ::setenv(SSL_CA_FILE, bundle = b, replace);
                    break;
                }
            }

            if (!bundle)
                message = _u8L("Could not detect system SSL certificate store. "
                               "preFlight will be unable to establish secure "
                               "network connections.");
            else
                message = DSKY::format(_L("preFlight detected system SSL certificate store in: %1%"), bundle);

            message += "\n" + DSKY::format(_L("To specify the system certificate store manually, please "
                                              "set the %1% environment variable to the correct CA bundle "
                                              "and restart the application."),
                                           SSL_CA_FILE);
        }

#endif // OPENSSL_CERT_OVERRIDE

        if (CURLcode ec = ::curl_global_init(CURL_GLOBAL_DEFAULT))
        {
            message += _u8L("CURL init has failed. preFlight will be unable to establish "
                            "network connections. See logs for additional details.");

            BOOST_LOG_TRIVIAL(error) << ::curl_easy_strerror(ec);
        }
    }

    ~CurlGlobalInit() { ::curl_global_cleanup(); }
};

std::unique_ptr<CurlGlobalInit> CurlGlobalInit::instance;

struct Http::priv
{
    enum
    {
        DEFAULT_TIMEOUT_CONNECT = 10,
        DEFAULT_TIMEOUT_MAX = 0,
        DEFAULT_SIZE_LIMIT = 5 * 1024 * 1024,
    };

    ::CURL *curl;
    ::curl_httppost *form;
    ::curl_httppost *form_end;
    ::curl_slist *headerlist;
    // Used for reading the body
    std::string buffer;
    // Used for storing file streams added as multipart form parts
    // Using a deque here because unlike vector it doesn't ivalidate pointers on insertion
    std::deque<fs::ifstream> form_files;
    std::string postfields;
    // Set when a request body could not be read from disk. The request is not sent and this is
    // reported through the error callback instead.
    std::string body_error;
    std::string error_buffer; // Used for CURLOPT_ERRORBUFFER
    size_t limit;
    bool cancel;
    std::unique_ptr<fs::ifstream> putFile;
    // PUT body held in memory, served by string_read_cb from put_body_offset; set by set_put_body(std::string).
    std::string put_body;
    size_t put_body_offset = 0;
    bool put_string_body = false;

    std::thread io_thread;
    Http::CompleteFn completefn;
    Http::ErrorFn errorfn;
    Http::ProgressFn progressfn;
    Http::IPResolveFn ipresolvefn;
    Http::RetryFn retryfn;
    Http::HeadersFn headersfn;
    ::curl_slist *resolvelist;

    priv(const std::string &url);
    ~priv();

    static bool ca_file_supported(::CURL *curl);
    static size_t writecb(void *data, size_t size, size_t nmemb, void *userp);
    static size_t headercb(void *data, size_t size, size_t nmemb, void *userp);
    static int xfercb(void *userp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow);
    static int xfercb_legacy(void *userp, double dltotal, double dlnow, double ultotal, double ulnow);
    static size_t form_file_read_cb(char *buffer, size_t size, size_t nitems, void *userp);
    static size_t string_read_cb(char *buffer, size_t size, size_t nitems, void *userp);
    static int string_seek_cb(void *userp, curl_off_t offset, int origin);

    void set_timeout_connect(long timeout);
    void set_timeout_max(long timeout);
    void form_add_file(const char *name, const fs::path &path, const std::string &filename);
    void set_post_body(const fs::path &path);
    void set_post_body(const std::string &body);
    void set_put_body(const fs::path &path);
    void set_put_body(const std::string &body);
    void set_range(const std::string &range);

    std::string curl_error(CURLcode curlcode);
    std::string body_size_error();
    void http_perform(const HttpRetryOpt &retry_opts = HttpRetryOpt::no_retry());
};

Http::priv::priv(const std::string &url)
    : curl(::curl_easy_init())
    , form(nullptr)
    , form_end(nullptr)
    , headerlist(nullptr)
    , resolvelist(nullptr)
    , error_buffer(CURL_ERROR_SIZE + 1, '\0')
    , limit(0)
    , cancel(false)
{
    Http::tls_global_init();

    if (curl == nullptr)
    {
        throw Luminary::RuntimeError(std::string("Could not construct Curl object"));
    }

    set_timeout_connect(DEFAULT_TIMEOUT_CONNECT);
    set_timeout_max(DEFAULT_TIMEOUT_MAX);
    ::curl_easy_setopt(curl, CURLOPT_URL, url.c_str()); // curl makes a copy internally
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, PREFLIGHT_APP_NAME "/" PREFLIGHT_VERSION);
    ::curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, &error_buffer.front());
    ::curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
}

Http::priv::~priv()
{
    ::curl_easy_cleanup(curl);
    ::curl_formfree(form);
    ::curl_slist_free_all(headerlist);
    ::curl_slist_free_all(resolvelist);
}

bool Http::priv::ca_file_supported(::CURL *curl)
{
#if defined(_WIN32) || defined(__APPLE__)
    bool res = false;
#else
    bool res = true;
#endif

    if (curl == nullptr)
    {
        return res;
    }

#if LIBCURL_VERSION_NUM >= 0x073000 // equivalent to v7.48 or greater
    ::curl_tlssessioninfo *tls;
    if (::curl_easy_getinfo(curl, CURLINFO_TLS_SSL_PTR, &tls) == CURLE_OK)
    {
        if (tls->backend == CURLSSLBACKEND_SCHANNEL || tls->backend == CURLSSLBACKEND_DARWINSSL)
        {
            // With Windows and OS X native SSL support, cert files cannot be set
            // DK: OSX is now not building CURL and links system one, thus we do not know which backend is installed. Still, false will be returned since the ifdef at the begining if this function.
            res = false;
        }
    }
#endif

    return res;
}

size_t Http::priv::writecb(void *data, size_t size, size_t nmemb, void *userp)
{
    auto self = static_cast<priv *>(userp);
    const char *cdata = static_cast<char *>(data);
    const size_t realsize = size * nmemb;
    const size_t limit = self->limit > 0 ? self->limit : DEFAULT_SIZE_LIMIT;
    if (self->buffer.size() + realsize > limit)
    {
        // This makes curl_easy_perform return CURLE_WRITE_ERROR
        return 0;
    }

    self->buffer.append(cdata, realsize);

    return realsize;
}

size_t Http::priv::headercb(void *data, size_t size, size_t nmemb, void *userp)
{
    std::string header(reinterpret_cast<char *>(data), size * nmemb);
    std::string *header_data = static_cast<std::string *>(userp);
    header_data->append(header);
    return size * nmemb;
}

int Http::priv::xfercb(void *userp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
    auto self = static_cast<priv *>(userp);
    bool cb_cancel = false;

    if (self->progressfn)
    {
        Progress progress(dltotal, dlnow, ultotal, ulnow, self->buffer);
        self->progressfn(progress, cb_cancel);
    }

    if (cb_cancel)
    {
        self->cancel = true;
    }

    return self->cancel;
}

int Http::priv::xfercb_legacy(void *userp, double dltotal, double dlnow, double ultotal, double ulnow)
{
    return xfercb(userp, dltotal, dlnow, ultotal, ulnow);
}

size_t Http::priv::form_file_read_cb(char *buffer, size_t size, size_t nitems, void *userp)
{
    auto stream = reinterpret_cast<fs::ifstream *>(userp);

    try
    {
        stream->read(buffer, size * nitems);
    }
    catch (const std::exception &)
    {
        return CURL_READFUNC_ABORT;
    }

    return stream->gcount();
}

size_t Http::priv::string_read_cb(char *buffer, size_t size, size_t nitems, void *userp)
{
    auto self = static_cast<priv *>(userp);
    const size_t left = self->put_body.size() - std::min(self->put_body_offset, self->put_body.size());
    const size_t count = std::min(left, size * nitems);
    if (count > 0)
    {
        std::memcpy(buffer, self->put_body.data() + self->put_body_offset, count);
        self->put_body_offset += count;
    }
    return count;
}

// Lets libcurl rewind the in-memory body, for a redirect or an authentication round trip.
int Http::priv::string_seek_cb(void *userp, curl_off_t offset, int origin)
{
    auto self = static_cast<priv *>(userp);
    if (origin != SEEK_SET || offset < 0 || static_cast<size_t>(offset) > self->put_body.size())
    {
        return CURL_SEEKFUNC_CANTSEEK;
    }
    self->put_body_offset = static_cast<size_t>(offset);
    return CURL_SEEKFUNC_OK;
}

void Http::priv::set_timeout_connect(long timeout)
{
    ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, timeout);
}

void Http::priv::set_timeout_max(long timeout)
{
    ::curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
}

// Message reported when a request body cannot be read from disk.
static std::string file_read_error(const fs::path &path)
{
    return DSKY::format(_u8L("Cannot read the file to upload: %1%"), path.string());
}

void Http::priv::form_add_file(const char *name, const fs::path &path, const std::string &filename)
{
    // We can't use CURLFORM_FILECONTENT, because curl doesn't support Unicode filenames on Windows
    // and so we use CURLFORM_STREAM with boost ifstream to read the file.

    boost::system::error_code ec;
    const boost::uintmax_t filesize = fs::file_size(path, ec);
    form_files.emplace_back(path, std::ios::in | std::ios::binary);
    if (ec || !form_files.back().is_open())
    {
        // The part would carry no bytes, so the form keeps no entry for it and the request is not sent.
        form_files.pop_back();
        body_error = file_read_error(path);
        return;
    }
    auto &stream = form_files.back();

    ::curl_formadd(&form, &form_end, CURLFORM_COPYNAME, name, CURLFORM_FILENAME, filename.c_str(), CURLFORM_CONTENTTYPE,
                   "application/octet-stream", CURLFORM_STREAM, static_cast<void *>(&stream),
#if LIBCURL_VERSION_NUM >= 0x072E00 // equivalent to v7.46 or higher
                   CURLFORM_CONTENTLEN, static_cast<curl_off_t>(filesize),
#else
                   CURLFORM_CONTENTSLENGTH, static_cast<long>(filesize),
#endif
                   CURLFORM_END);
}

void Http::priv::set_post_body(const fs::path &path)
{
    boost::system::error_code ec;
    const boost::uintmax_t filesize = fs::file_size(path, ec);
    // Binary so the bytes sent are the bytes on disk.
    fs::ifstream file(path, std::ios::in | std::ios::binary);
    if (ec || !file.is_open())
    {
        body_error = file_read_error(path);
        return;
    }

    std::string file_content;
    file_content.resize(static_cast<size_t>(filesize));
    if (filesize > 0)
    {
        file.read(&file_content[0], static_cast<std::streamsize>(filesize));
    }
    if (file.bad() || static_cast<boost::uintmax_t>(file.gcount()) != filesize)
    {
        body_error = file_read_error(path);
        return;
    }

    postfields = std::move(file_content);
}

void Http::priv::set_post_body(const std::string &body)
{
    postfields = body;
}

void Http::priv::set_put_body(const fs::path &path)
{
    boost::system::error_code ec;
    const boost::uintmax_t filesize = fs::file_size(path, ec);
    auto file = std::make_unique<fs::ifstream>(path, std::ios::in | std::ios::binary);
    if (ec || !file->is_open())
    {
        body_error = file_read_error(path);
        return;
    }

    putFile = std::move(file);
    ::curl_easy_setopt(curl, CURLOPT_READDATA, (void *) (putFile.get()));
    ::curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(filesize));
}

void Http::priv::set_put_body(const std::string &body)
{
    put_body = body;
    put_body_offset = 0;
    put_string_body = true;
    // A known size makes libcurl send Content-Length (0 for an empty body) instead of chunked encoding.
    ::curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(put_body.size()));
}

void Http::priv::set_range(const std::string &range)
{
    ::curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
}

std::string Http::priv::curl_error(CURLcode curlcode)
{
    return (boost::format("%1%:\n%2%\n[Error %3%]") % ::curl_easy_strerror(curlcode) % error_buffer.c_str() % curlcode)
        .str();
}

std::string Http::priv::body_size_error()
{
    return (boost::format("HTTP body data size exceeded limit (%1% bytes)") % limit).str();
}

bool is_transient_error(CURLcode res, long http_status)
{
    if (res == CURLE_OK || res == CURLE_HTTP_RETURNED_ERROR)
        return http_status == 408 || http_status >= 500;
    return res == CURLE_COULDNT_CONNECT || res == CURLE_COULDNT_RESOLVE_HOST || res == CURLE_OPERATION_TIMEDOUT;
}

void Http::priv::http_perform(const HttpRetryOpt &retry_opts)
{
    if (!body_error.empty())
    {
        // The body is missing, so the request is not sent at all.
        putFile.reset();
        if (errorfn)
        {
            errorfn(std::string(), body_error, 0);
        }
        return;
    }

    using namespace std::chrono_literals;
    static thread_local std::mt19937 generator;
    std::uniform_int_distribution<std::chrono::milliseconds::rep> randomized_delay(
        retry_opts.initial_delay.count(), (retry_opts.initial_delay.count() * 3) / 2);

    ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    ::curl_easy_setopt(curl, CURLOPT_POSTREDIR, CURL_REDIR_POST_ALL);
    // Redirects are followed a bounded number of times and only to http(s): an upload carries
    // the host's credentials and file body.
    ::curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
#if LIBCURL_VERSION_NUM >= 0x075500 // 7.85.0
    ::curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
    ::curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writecb);
    ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, static_cast<void *>(this));
    ::curl_easy_setopt(curl, CURLOPT_READFUNCTION, form_file_read_cb);
    if (put_string_body)
    {
        // An in-memory PUT body is served from this object instead of a file stream.
        ::curl_easy_setopt(curl, CURLOPT_READFUNCTION, string_read_cb);
        ::curl_easy_setopt(curl, CURLOPT_READDATA, static_cast<void *>(this));
        ::curl_easy_setopt(curl, CURLOPT_SEEKFUNCTION, string_seek_cb);
        ::curl_easy_setopt(curl, CURLOPT_SEEKDATA, static_cast<void *>(this));
    }

    ::curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
#if LIBCURL_VERSION_NUM >= 0x072000 // equivalent to v7.32 or higher
    ::curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfercb);
    ::curl_easy_setopt(curl, CURLOPT_XFERINFODATA, static_cast<void *>(this));
#ifndef _WIN32
    (void) xfercb_legacy; // prevent unused function warning
#endif
#else
    ::curl_easy_setopt(curl, CURLOPT_PROGRESSFUNCTION, xfercb);
    ::curl_easy_setopt(curl, CURLOPT_PROGRESSDATA, static_cast<void *>(this));
#endif

    ::curl_easy_setopt(curl, CURLOPT_VERBOSE, get_logging_level() >= 5);

    std::string header_data;
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, headercb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &header_data);

    if (headerlist != nullptr)
    {
        ::curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerlist);
    }

    if (form != nullptr)
    {
        ::curl_easy_setopt(curl, CURLOPT_HTTPPOST, form);
    }

    if (!postfields.empty())
    {
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDS, postfields.c_str());
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, postfields.size());
    }

    bool retry;
    CURLcode res;
    long http_status = 0;
    std::chrono::milliseconds delay = std::chrono::milliseconds(randomized_delay(generator));
    size_t num_retries = 0;
    do
    {
        // break if canceled outside
        if (retryfn && !retryfn(num_retries + 1, num_retries < retry_opts.max_retries ? delay.count() : 0))
        {
            res = CURLE_ABORTED_BY_CALLBACK;
            cancel = true;
            break;
        }
        // Every attempt sends an in-memory body from its start.
        put_body_offset = 0;
        res = ::curl_easy_perform(curl);

        if (res == CURLE_OK)
            ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        retry = retry_opts.initial_delay > 0ms && is_transient_error(res, http_status);
        if (retry && retry_opts.max_retries > 0 && num_retries >= retry_opts.max_retries)
            retry = false;
        if (retry)
        {
            num_retries++;
            BOOST_LOG_TRIVIAL(error) << "HTTP Transient error (code=" << res << ", http_status=" << http_status
                                     << "), retrying in " << delay.count() / 1000.0f << " s";
            std::this_thread::sleep_for(delay);
            delay = std::min(delay * 2, retry_opts.max_delay);
        }
    } while (retry);

    putFile.reset();

    if (res != CURLE_OK)
    {
        if (res == CURLE_ABORTED_BY_CALLBACK)
        {
            if (cancel)
            {
                // The abort comes from the request being cancelled programatically
                Progress dummyprogress(0, 0, 0, 0, std::string());
                bool cancel = true;
                if (progressfn)
                {
                    progressfn(dummyprogress, cancel);
                }
            }
            else
            {
                // The abort comes from the CURLOPT_READFUNCTION callback, which means reading file failed
                if (errorfn)
                {
                    errorfn(std::move(buffer), "Error reading file for file upload", 0);
                }
            }
        }
        else if (res == CURLE_WRITE_ERROR)
        {
            if (errorfn)
            {
                errorfn(std::move(buffer), body_size_error(), 0);
            }
        }
        else
        {
            if (errorfn)
            {
                errorfn(std::move(buffer), curl_error(res), 0);
            }
        };
    }
    else
    {
        if (http_status >= 400)
        {
            if (errorfn)
            {
                errorfn(std::move(buffer), std::string(), http_status);
            }
        }
        else
        {
            if (headersfn && !header_data.empty())
            {
                headersfn(header_data);
            }
            if (completefn)
            {
                completefn(std::move(buffer), http_status);
            }
            if (ipresolvefn)
            {
                char *ct;
                res = curl_easy_getinfo(curl, CURLINFO_PRIMARY_IP, &ct);
                if ((CURLE_OK == res) && ct)
                {
                    ipresolvefn(ct);
                }
            }
        }
    }
}

Http::Http(const std::string &url) : p(new priv(url)) {}

// Public

const HttpRetryOpt &HttpRetryOpt::default_retry()
{
    using namespace std::chrono_literals;
    static HttpRetryOpt val = {500ms, std::chrono::milliseconds(MAX_RETRY_DELAY_MS), MAX_RETRIES};
    return val;
}

const HttpRetryOpt &HttpRetryOpt::no_retry()
{
    using namespace std::chrono_literals;
    static HttpRetryOpt val = {0ms};
    return val;
}

Http::Http(Http &&other) : p(std::move(other.p)) {}

Http::~Http()
{
    assert(!p || !p->putFile);
    if (p && p->io_thread.joinable())
    {
        p->io_thread.detach();
    }
}

Http &Http::timeout_connect(long timeout)
{
    if (timeout < 1)
    {
        timeout = priv::DEFAULT_TIMEOUT_CONNECT;
    }
    if (p)
    {
        p->set_timeout_connect(timeout);
    }
    return *this;
}

Http &Http::timeout_max(long timeout)
{
    if (timeout < 1)
    {
        timeout = priv::DEFAULT_TIMEOUT_MAX;
    }
    if (p)
    {
        p->set_timeout_max(timeout);
    }
    return *this;
}

Http &Http::size_limit(size_t sizeLimit)
{
    if (p)
    {
        p->limit = sizeLimit;
    }
    return *this;
}

Http &Http::set_range(const std::string &range)
{
    if (p)
    {
        p->set_range(range);
    }
    return *this;
}

Http &Http::header(std::string name, const std::string &value)
{
    if (!p)
    {
        return *this;
    }

    if (name.size() > 0)
    {
        name.append(": ").append(value);
    }
    else
    {
        name.push_back(':');
    }
    p->headerlist = curl_slist_append(p->headerlist, name.c_str());
    return *this;
}

Http &Http::remove_header(std::string name)
{
    if (p)
    {
        name.push_back(':');
        p->headerlist = curl_slist_append(p->headerlist, name.c_str());
    }

    return *this;
}

// Authorization by HTTP digest, based on RFC2617.
Http &Http::auth_digest(const std::string &user, const std::string &password)
{
    curl_easy_setopt(p->curl, CURLOPT_USERNAME, user.c_str());
    curl_easy_setopt(p->curl, CURLOPT_PASSWORD, password.c_str());
    curl_easy_setopt(p->curl, CURLOPT_HTTPAUTH, CURLAUTH_DIGEST);

    return *this;
}

Http &Http::auth_basic(const std::string &user, const std::string &password)
{
    curl_easy_setopt(p->curl, CURLOPT_USERNAME, user.c_str());
    curl_easy_setopt(p->curl, CURLOPT_PASSWORD, password.c_str());
    curl_easy_setopt(p->curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);

    return *this;
}

Http &Http::ca_file(const std::string &name)
{
    if (p && priv::ca_file_supported(p->curl))
    {
        ::curl_easy_setopt(p->curl, CURLOPT_CAINFO, name.c_str());
    }

    return *this;
}

Http &Http::form_add(const std::string &name, const std::string &contents)
{
    if (p)
    {
        ::curl_formadd(&p->form, &p->form_end, CURLFORM_COPYNAME, name.c_str(), CURLFORM_COPYCONTENTS, contents.c_str(),
                       CURLFORM_END);
    }

    return *this;
}

Http &Http::form_add_file(const std::string &name, const fs::path &path)
{
    if (p)
    {
        // The part carries the file's own name.
        p->form_add_file(name.c_str(), path.c_str(), path.filename().string());
    }
    return *this;
}

Http &Http::form_add_file(const std::string &name, const fs::path &path, const std::string &filename)
{
    if (p)
    {
        p->form_add_file(name.c_str(), path.c_str(), filename);
    }
    return *this;
}

// Tells libcurl to ignore certificate revocation checks in case of missing or offline distribution points for those SSL backends where such behavior is present.
// This option is only supported for Schannel (the native Windows SSL library). No-op on other platforms.
Http &Http::ssl_revoke_best_effort(bool set)
{
#ifdef WIN32
    if (p && set)
    {
        ::curl_easy_setopt(p->curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_REVOKE_BEST_EFFORT);
    }
#endif
    return *this;
}

Http &Http::set_post_body(const fs::path &path)
{
    if (p)
    {
        p->set_post_body(path);
    }
    return *this;
}

Http &Http::set_post_body(const std::string &body)
{
    if (p)
    {
        p->set_post_body(body);
    }
    return *this;
}

Http &Http::set_referer(const std::string &referer)
{
    if (p)
    {
        ::curl_easy_setopt(p->curl, CURLOPT_REFERER, referer.c_str());
    }
    return *this;
}

Http &Http::set_put_body(const fs::path &path)
{
    if (p)
    {
        p->set_put_body(path);
    }
    return *this;
}

Http &Http::set_put_body(const std::string &body)
{
    if (p)
    {
        p->set_put_body(body);
    }
    return *this;
}

Http &Http::on_complete(CompleteFn fn)
{
    if (p)
    {
        p->completefn = std::move(fn);
    }
    return *this;
}

Http &Http::on_error(ErrorFn fn)
{
    if (p)
    {
        p->errorfn = std::move(fn);
    }
    return *this;
}

Http &Http::on_progress(ProgressFn fn)
{
    if (p)
    {
        p->progressfn = std::move(fn);
    }
    return *this;
}

Http &Http::on_ip_resolve(IPResolveFn fn)
{
    if (p)
    {
        p->ipresolvefn = std::move(fn);
    }
    return *this;
}

Http &Http::on_retry(RetryFn fn)
{
    if (p)
    {
        p->retryfn = std::move(fn);
    }
    return *this;
}

Http &Http::on_headers(HeadersFn fn)
{
    if (p)
    {
        p->headersfn = std::move(fn);
    }
    return *this;
}

Http &Http::resolve(const std::string &host, unsigned port, const std::string &ip_address)
{
    if (p && !host.empty() && !ip_address.empty())
    {
        // Format: "hostname:port:address" - tells curl to use this IP for the given host:port
        std::string resolve_entry = host + ":" + std::to_string(port) + ":" + ip_address;
        p->resolvelist = curl_slist_append(p->resolvelist, resolve_entry.c_str());
        ::curl_easy_setopt(p->curl, CURLOPT_RESOLVE, p->resolvelist);
    }
    return *this;
}

Http &Http::cookie_file(const std::string &file_path)
{
    if (p)
    {
        ::curl_easy_setopt(p->curl, CURLOPT_COOKIEFILE, file_path.c_str());
    }
    return *this;
}

Http &Http::cookie_jar(const std::string &file_path)
{
    if (p)
    {
        ::curl_easy_setopt(p->curl, CURLOPT_COOKIEJAR, file_path.c_str());
    }
    return *this;
}

Http::Ptr Http::perform(const HttpRetryOpt &retry_opts)
{
    auto self = std::make_shared<Http>(std::move(*this));

    if (self->p)
    {
        auto io_thread = start_thread("pf_http", [self, &retry_opts]() { self->p->http_perform(retry_opts); });
        self->p->io_thread = std::move(io_thread);
    }

    return self;
}

void Http::perform_sync(const HttpRetryOpt &retry_opts)
{
    if (p)
    {
        p->http_perform(retry_opts);
    }
}

void Http::cancel()
{
    if (p)
    {
        p->cancel = true;
    }
}

Http Http::get(std::string url)
{
    return Http{std::move(url)};
}

Http Http::post(std::string url)
{
    Http http{std::move(url)};
    curl_easy_setopt(http.p->curl, CURLOPT_POST, 1L);
    return http;
}

Http Http::put(std::string url)
{
    Http http{std::move(url)};
    curl_easy_setopt(http.p->curl, CURLOPT_UPLOAD, 1L);
    return http;
}

Http Http::del(const std::string &url)
{
    Http http{url};
    // The method is replaced only; with no upload or POST option set, no body is sent.
    curl_easy_setopt(http.p->curl, CURLOPT_CUSTOMREQUEST, "DELETE");
    return http;
}

bool Http::ca_file_supported()
{
    ::CURL *curl = ::curl_easy_init();
    bool res = priv::ca_file_supported(curl);
    if (curl != nullptr)
    {
        ::curl_easy_cleanup(curl);
    }
    return res;
}

std::string Http::tls_global_init()
{
    if (!CurlGlobalInit::instance)
        CurlGlobalInit::instance = std::make_unique<CurlGlobalInit>();

    return CurlGlobalInit::instance->message;
}

std::string Http::tls_system_cert_store()
{
    std::string ret;

#ifdef OPENSSL_CERT_OVERRIDE
    ret = ::getenv(X509_get_default_cert_file_env());
#endif

    return ret;
}

std::string Http::url_encode(const std::string &str)
{
    ::CURL *curl = ::curl_easy_init();
    if (curl == nullptr)
    {
        return str;
    }
    char *ce = ::curl_easy_escape(curl, str.c_str(), str.length());
    std::string encoded = std::string(ce);

    ::curl_free(ce);
    ::curl_easy_cleanup(curl);

    return encoded;
}

std::ostream &operator<<(std::ostream &os, const Http::Progress &progress)
{
    os << "Http::Progress("
       << "dltotal = " << progress.dltotal << ", dlnow = " << progress.dlnow << ", ultotal = " << progress.ultotal
       << ", ulnow = " << progress.ulnow << ")";
    return os;
}

} // namespace Luminary
