///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2020 - 2023 Vojtěch Bubník @bubnikv, Lukáš Hejl @hejllukas, Lukáš Matěna @lukasmatena, Roman Beránek @zavorka
///|/
///|/ the worker-count policy folded in from utils.cpp:
///|/ Copyright (c) Prusa Research 2016 - 2023 Pavel Mikuš @Godrak, Oleksandra Iushchenko @YuSanka, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Filip Sykala @Jony01, David Kocík @kocikdav, Roman Beránek @zavorka, Enrico Turri @enricoturri1966, Tomáš Mészáros @tamasmeszaros, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2021 Justin Schuh @jschuh
///|/ Copyright (c) Slic3r 2013 - 2015 Alessandro Ranellucci @alranel
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#ifdef _WIN32
#include <windows.h>
#include <boost/nowide/convert.hpp>
#else
// any posix system
#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif // __APPLE__
#endif

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <algorithm>
#include <ostream>
#include <sstream>
#include <cassert>
#include <cstddef>
#include <cstring>

// We are using quite an old TBB 2017 U7, which does not support global control API officially.
// Before we update our build servers, let's use the old API, which is deprecated in up to date TBB.
#include <tbb/tbb.h>
#if !defined(TBB_VERSION_MAJOR)
#include <tbb/version.h>
#endif
#if !defined(TBB_VERSION_MAJOR)
static_assert(false, "TBB_VERSION_MAJOR not defined");
#endif
#if TBB_VERSION_MAJOR >= 2021
#define TBB_HAS_GLOBAL_CONTROL
#endif
#ifdef TBB_HAS_GLOBAL_CONTROL
#include <tbb/global_control.h>
#else
#include <tbb/task_scheduler_init.h>
#endif

#include "Thread.hpp"
#include "LocalesUtils.hpp"
// Named threads are registered with the crash report.
#include "luminary/platform/crash/CrashReport.hpp"

namespace Luminary
{

#ifdef _WIN32
// The new API is better than the old SEH style thread naming since the names also show up in crash dumpsand ETW traces.
// Because the new API is only available on newer Windows 10, look it up dynamically.

typedef HRESULT(__stdcall *SetThreadDescriptionType)(HANDLE, PCWSTR);
typedef HRESULT(__stdcall *GetThreadDescriptionType)(HANDLE, PWSTR *);

static bool s_SetGetThreadDescriptionInitialized = false;
static HMODULE s_hKernel32 = nullptr;
static SetThreadDescriptionType s_fnSetThreadDescription = nullptr;
static GetThreadDescriptionType s_fnGetThreadDescription = nullptr;

static bool WindowsGetSetThreadNameAPIInitialize()
{
    if (!s_SetGetThreadDescriptionInitialized)
    {
        // Not thread safe! It is therefore a good idea to name the main thread before spawning worker threads
        // to initialize
        s_hKernel32 = LoadLibraryW(L"Kernel32.dll");
        if (s_hKernel32)
        {
            s_fnSetThreadDescription = (SetThreadDescriptionType)::GetProcAddress(s_hKernel32, "SetThreadDescription");
            s_fnGetThreadDescription = (GetThreadDescriptionType)::GetProcAddress(s_hKernel32, "GetThreadDescription");
        }
        s_SetGetThreadDescriptionInitialized = true;
    }
    return s_fnSetThreadDescription && s_fnGetThreadDescription;
}

#ifndef NDEBUG
// Use the old way by throwing an exception, so at least in Debug mode the thread names are shown by the debugger.
static constexpr DWORD MSVC_SEH_EXCEPTION_NAME_THREAD = 0x406D1388;

#pragma pack(push, 8)
typedef struct tagTHREADNAME_INFO
{
    DWORD dwType;     // Must be 0x1000.
    LPCSTR szName;    // Pointer to name (in user addr space).
    DWORD dwThreadID; // Thread ID (-1=caller thread).
    DWORD dwFlags;    // Reserved for future use, must be zero.
} THREADNAME_INFO;
#pragma pack(pop)

static void WindowsSetThreadNameSEH(HANDLE hThread, const char *thread_name)
{
    THREADNAME_INFO info;
    info.dwType = 0x1000;
    info.szName = thread_name;
    info.dwThreadID = ::GetThreadId(hThread);
    info.dwFlags = 0;
    __try
    {
        RaiseException(MSVC_SEH_EXCEPTION_NAME_THREAD, 0, sizeof(info) / sizeof(ULONG_PTR), (ULONG_PTR *) &info);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}
#endif // NDEBUG

static bool WindowsSetThreadName(HANDLE hThread, const char *thread_name)
{
    if (!WindowsGetSetThreadNameAPIInitialize())
    {
#ifdef NDEBUG
        return false;
#else   // NDEBUG
        // Running on Windows 7 or old Windows 7 in debug mode,
        // inform the debugger about the thread name by throwing an SEH.
        WindowsSetThreadNameSEH(hThread, thread_name);
        return true;
#endif  // NDEBUG
    }

    size_t len = strlen(thread_name);
    if (len < 1024)
    {
        // Allocate the temp string on stack.
        wchar_t buf[1024];
        s_fnSetThreadDescription(hThread, boost::nowide::widen(buf, 1024, thread_name));
    }
    else
    {
        // Allocate dynamically.
        s_fnSetThreadDescription(hThread, boost::nowide::widen(thread_name).c_str());
    }
    return true;
}

bool set_thread_name(std::thread &thread, const char *thread_name)
{
    return WindowsSetThreadName(static_cast<HANDLE>(thread.native_handle()), thread_name);
}

bool set_thread_name(boost::thread &thread, const char *thread_name)
{
    return WindowsSetThreadName(static_cast<HANDLE>(thread.native_handle()), thread_name);
}

// Set once the calling thread has been named, so the TBB observer does not rename it.
static thread_local bool t_crash_thread_named = false;

bool set_current_thread_name(const char *thread_name)
{
    // The crash report shows the thread under this name, and the guarantee leaves the capture room
    // after a stack overflow.
    crash::set_thread_name(thread_name);
    crash::set_stack_guarantee();
    t_crash_thread_named = true;
    return WindowsSetThreadName(::GetCurrentThread(), thread_name);
}

std::optional<std::string> get_current_thread_name()
{
    if (!WindowsGetSetThreadNameAPIInitialize())
        return std::nullopt;

    wchar_t *ptr = nullptr;
    s_fnGetThreadDescription(::GetCurrentThread(), &ptr);
    return (ptr == nullptr) ? std::string() : boost::nowide::narrow(ptr);
}

#else // _WIN32

#ifdef __APPLE__

// Appe screwed the Posix norm.
bool set_thread_name(std::thread &thread, const char *thread_name)
{
    // not supported
    //   	pthread_setname_np(thread.native_handle(), thread_name);
    return false;
}

bool set_thread_name(boost::thread &thread, const char *thread_name)
{
    // not supported
    //   	pthread_setname_np(thread.native_handle(), thread_name);
    return false;
}

#if defined(PREFLIGHT_CRASH_REPORT)
// Set once the calling thread has been named, so the TBB observer does not rename it.
static thread_local bool t_crash_thread_named = false;
#endif

bool set_current_thread_name(const char *thread_name)
{
#if defined(PREFLIGHT_CRASH_REPORT)
    // The crash report shows the thread under this name, and the guarantee leaves the capture room
    // after a stack overflow.
    crash::set_thread_name(thread_name);
    crash::set_stack_guarantee();
    t_crash_thread_named = true;
#endif
    pthread_setname_np(thread_name);
    return true;
}

std::optional<std::string> get_current_thread_name()
{
    // not supported
    //	char buf[16];
    //	return std::string(thread_getname_np(buf, 16) == 0 ? buf : "");
    return std::nullopt;
}

#else

// posix
bool set_thread_name(std::thread &thread, const char *thread_name)
{
    pthread_setname_np(thread.native_handle(), thread_name);
    return true;
}

bool set_thread_name(boost::thread &thread, const char *thread_name)
{
    pthread_setname_np(thread.native_handle(), thread_name);
    return true;
}

#if defined(PREFLIGHT_CRASH_REPORT)
// Set once the calling thread has been named, so the TBB observer does not rename it.
static thread_local bool t_crash_thread_named = false;
#endif

bool set_current_thread_name(const char *thread_name)
{
#if defined(PREFLIGHT_CRASH_REPORT)
    // The crash report shows the thread under this name, and the guarantee leaves the capture room
    // after a stack overflow.
    crash::set_thread_name(thread_name);
    crash::set_stack_guarantee();
    t_crash_thread_named = true;
#endif
    pthread_setname_np(pthread_self(), thread_name);
    return true;
}

std::optional<std::string> get_current_thread_name()
{
    char buf[16];
    return std::string(pthread_getname_np(pthread_self(), buf, 16) == 0 ? buf : "");
}

#endif

#endif // _WIN32

// To be called at the start of the application to save the current thread ID as the main (UI) thread ID.
static boost::thread::id g_main_thread_id;

void save_main_thread_id()
{
    g_main_thread_id = boost::this_thread::get_id();
}

// Retrieve the cached main (UI) thread ID.
boost::thread::id get_main_thread_id()
{
    return g_main_thread_id;
}

// Checks whether the main (UI) thread is active.
bool is_main_thread_active()
{
    return get_main_thread_id() == boost::this_thread::get_id();
}

static thread_local ThreadData s_thread_data;
ThreadData &thread_data()
{
    return s_thread_data;
}

// Live-updatable TBB thread cap. Pass count == 0 to release the cap entirely (full speed).
// The cap is destroyed and recreated when the user changes the preference, but never at process
// exit: TBB tears its scheduler down in the DLL's TLS-destructor phase, before the atexit table
// runs, and with a one-thread cap that teardown completes synchronously, so a static destructor
// releasing the global_control afterwards dereferences freed control storage (an access
// violation at exit). Leaking the object is harmless; TBB never touches it during shutdown.
#ifdef TBB_HAS_GLOBAL_CONTROL
static tbb::global_control *g_tbb_thread_cap = nullptr;
#else
static tbb::task_scheduler_init *g_tbb_thread_cap = nullptr;
#endif

void enforce_thread_count(const std::size_t count)
{
    delete g_tbb_thread_cap;
    g_tbb_thread_cap = nullptr;
#ifdef TBB_HAS_GLOBAL_CONTROL
    if (count > 0)
        g_tbb_thread_cap = new tbb::global_control(tbb::global_control::max_allowed_parallelism, count);
#else  // TBB_HAS_GLOBAL_CONTROL
    if (count > 0)
        g_tbb_thread_cap = new tbb::task_scheduler_init(count);
#endif // TBB_HAS_GLOBAL_CONTROL
}

std::size_t tbb_parallelism()
{
    const std::size_t arena = std::size_t(tbb::this_task_arena::max_concurrency());
#ifdef TBB_HAS_GLOBAL_CONTROL
    // A cap above the arena's concurrency grants no more threads than the arena has
    if (g_tbb_thread_cap != nullptr)
        return std::min(arena, tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism));
#endif // TBB_HAS_GLOBAL_CONTROL
    if (thread_count && *thread_count > 0)
        return std::min(arena, *thread_count);
    return arena;
}

// Spawn (n - 1) worker threads on Intel TBB thread pool and name them by an index and a system thread ID.
// Also it sets locale of the worker threads to "C" for the G-code generator to produce "." as a decimal separator.
void name_tbb_thread_pool_threads_set_locale()
{
    static bool initialized = false;
    if (initialized)
        return;
    initialized = true;

    // Fix for Linux hang when run with non standard task affinity
    // TBB will respect the task affinity mask on Linux and spawn less threads than std::thread::hardware_concurrency().
    //	const size_t nthreads_hw = std::thread::hardware_concurrency();
    const size_t nthreads_hw = tbb::this_task_arena::max_concurrency();
    size_t nthreads = nthreads_hw;
    if (thread_count)
    {
        nthreads = std::min(nthreads_hw, *thread_count);
    }

    enforce_thread_count(nthreads);

    size_t nthreads_running(0);
    std::condition_variable cv;
    std::mutex cv_m;
    auto master_thread_id = std::this_thread::get_id();
    tbb::parallel_for(tbb::blocked_range<size_t>(0, nthreads, 1),
                      [&nthreads_running, nthreads, &master_thread_id, &cv,
                       &cv_m](const tbb::blocked_range<size_t> &range)
                      {
                          assert(range.begin() + 1 == range.end());
                          if (std::unique_lock<std::mutex> lk(cv_m); ++nthreads_running == nthreads)
                          {
                              lk.unlock();
                              // All threads are spinning.
                              // Wake them up.
                              cv.notify_all();
                          }
                          else
                          {
                              // Wait for the last thread to wake the others.
                              cv.wait(lk, [&nthreads_running, nthreads] { return nthreads_running == nthreads; });
                          }
                          auto thread_id = std::this_thread::get_id();
                          if (thread_id == master_thread_id)
                          {
                              // The calling thread runs the 0'th task.
                              assert(range.begin() == 0);
                          }
                          else
                          {
                              assert(range.begin() > 0);
                              std::ostringstream name;
                              name << "pf_tbb_" << range.begin();
                              set_current_thread_name(name.str().c_str());
                              // Set locales of the worker thread to "C".
                              set_c_locales();
                          }
                      });
}

void set_current_thread_qos()
{
#ifdef __APPLE__
    // OSX specific: Set Quality of Service to "user initiated", so that the threads will be scheduled to high performance
    // cores if available.
    // With QOS_CLASS_USER_INITIATED the worker threads drop priority once slicer loses user focus.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif // __APPLE__
}

void register_tbb_worker_thread()
{
#if defined(PREFLIGHT_CRASH_REPORT)
    if (!t_crash_thread_named)
    {
        crash::set_thread_name("pf_tbb");
        crash::set_stack_guarantee();
        t_crash_thread_named = true;
    }
#endif
}

void register_main_thread_pool()
{
    // Observes the main thread's arena only, and once. The observer is never destroyed, like the thread cap
    if (!is_main_thread_active())
        return;
    static TBBWorkerRegistrar *registrar = new TBBWorkerRegistrar();
    (void) registrar;
}

void ThreadData::tbb_worker_thread_set_c_locales()
{
    //    static std::atomic<int> cnt = 0;
    //    std::cout << "TBBLocalesSetter Entering " << cnt ++ << " ID " << std::this_thread::get_id() << "\n";
    if (!m_tbb_worker_thread_c_locales_set)
    {
        // Set locales of the worker thread to "C".
        set_c_locales();
        // OSX specific: Elevate QOS on Apple Silicon.
        set_current_thread_qos();
        // A worker created after the naming barrier is registered with the crash report here
        register_tbb_worker_thread();
        m_tbb_worker_thread_c_locales_set = true;
    }
}

} // namespace Luminary
