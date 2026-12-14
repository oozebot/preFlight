///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2020 - 2023 Vojtěch Bubník @bubnikv
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/platform/concurrency/WorkerPolicy.hpp"

#include <boost/thread.hpp>
#include <tbb/task_scheduler_observer.h>
#include <tbb/enumerable_thread_specific.h>
#include <oneapi/tbb/task_scheduler_observer.h>
#include <boost/thread/thread.hpp>
#include <cstddef>
#include <utility>
#include <string>
#include <thread>
#include <random>
#include <optional>

namespace Luminary
{

// Set / get thread name.
// Returns false if the API is not supported.
//
// It is a good idea to name the main thread before spawning children threads, because dynamic linking is used on Windows 10
// to initialize Get/SetThreadDescription functions, which is not thread safe.
//
// pthread_setname_np supports maximum 15 character thread names! (16th character is the null terminator)
//
// Methods taking the thread as an argument are not supported by OSX.
// Naming threads is only supported on newer Windows 10.

bool set_thread_name(std::thread &thread, const char *thread_name);
inline bool set_thread_name(std::thread &thread, const std::string &thread_name)
{
    return set_thread_name(thread, thread_name.c_str());
}
bool set_thread_name(boost::thread &thread, const char *thread_name);
inline bool set_thread_name(boost::thread &thread, const std::string &thread_name)
{
    return set_thread_name(thread, thread_name.c_str());
}
bool set_current_thread_name(const char *thread_name);
inline bool set_current_thread_name(const std::string &thread_name)
{
    return set_current_thread_name(thread_name.c_str());
}

// To be called at the start of the application to save the current thread ID as the main (UI) thread ID.
void save_main_thread_id();
// Retrieve the cached main (UI) thread ID.
boost::thread::id get_main_thread_id();
// Checks whether the main (UI) thread is active.
bool is_main_thread_active();

// OSX specific: Set Quality of Service to "user initiated", so that the threads will be scheduled to high performance
// cores if available.
void set_current_thread_qos();

// Returns nullopt if not supported.
// Not supported by OSX.
// Naming threads is only supported on newer Windows 10.
std::optional<std::string> get_current_thread_name();

// To be called somewhere before the TBB threads are spinned for the first time, to
// give them names recognizible in the debugger.
// Also it sets locale of the worker threads to "C" for the G-code generator to produce "." as a decimal separator.
void name_tbb_thread_pool_threads_set_locale();

// Registers the calling TBB worker with the crash report as "pf_tbb" and gives it the stack guarantee, once per
// thread. A thread named already keeps its name.
void register_tbb_worker_thread();

// A thread's name, copied into the new thread by a starter. It keeps at most 15 characters, the most a POSIX thread
// name can hold, and cuts a longer name there.
struct ThreadName
{
    explicit ThreadName(const char *name) noexcept
    {
        std::size_t i = 0;
        for (; name != nullptr && name[i] != '\0' && i + 1 < sizeof(text); ++i)
            text[i] = name[i];
        text[i] = '\0';
    }
    char text[16];
};

// Every thread preFlight starts is started by start_thread or create_thread. The new thread's first statement
// registers it with the crash report under `name` (set_current_thread_name claims its activity slot, then its stack
// guarantee), so a fault on it waits for the UI's recovery and its row in the report shows the name. Then it runs
// `fn`, which takes no argument. `name` starts with pf_ and has at most 15 characters, and the thread keeps a copy.
template<class Fn>
std::thread start_thread(const char *name, Fn &&fn)
{
    return std::thread(
        [thread_name = ThreadName(name), fn = std::forward<Fn>(fn)]() mutable
        {
            set_current_thread_name(thread_name.text);
            fn();
        });
}

// Starts a boost::thread the same way, with the stack size of a TBB worker.
template<class Fn>
inline boost::thread create_thread(const char *name, boost::thread::attributes &attrs, Fn &&fn)
{
    // Duplicating the stack allocation size of Thread Building Block worker
    // threads of the thread pool: allocate 4MB on a 64bit system, allocate 2MB
    // on a 32bit system by default.

    attrs.set_stack_size((sizeof(void *) == 4) ? (2048 * 1024) : (4096 * 1024));
    return boost::thread{attrs, [thread_name = ThreadName(name), fn = std::forward<Fn>(fn)]() mutable
                         {
                             set_current_thread_name(thread_name.text);
                             fn();
                         }};
}

template<class Fn>
inline boost::thread create_thread(const char *name, Fn &&fn)
{
    boost::thread::attributes attrs;
    return create_thread(name, attrs, std::forward<Fn>(fn));
}

// Registers each TBB worker that enters the arena of the thread that constructs it with the crash report, once per
// worker, so a fault on a worker of a parallel loop that runs outside a slice waits for the UI's recovery. It sets no
// locale and no QoS, so it may observe the UI thread's arena. Every thread that runs parallel loops outside a slice
// holds one while it runs them.
class TBBWorkerRegistrar : public tbb::task_scheduler_observer
{
public:
    TBBWorkerRegistrar() { this->observe(true); }
    ~TBBWorkerRegistrar() override { this->observe(false); }
    void on_scheduler_entry(bool is_worker) override
    {
        if (is_worker)
            register_tbb_worker_thread();
    }
};

class ThreadData
{
public:
    std::mt19937 &random_generator()
    {
        if (!m_random_generator_initialized)
        {
            std::random_device rd;
            m_random_generator.seed(rd());
            m_random_generator_initialized = true;
        }
        return m_random_generator;
    }

    void tbb_worker_thread_set_c_locales();

private:
    std::mt19937 m_random_generator;
    bool m_random_generator_initialized{false};
    bool m_tbb_worker_thread_c_locales_set{false};
};

ThreadData &thread_data();

// For unknown reasons and in sporadic cases when GCode export is processing, some participating thread
// in tbb::parallel_pipeline has not set locales to "C", probably because this thread is newly spawned.
// So in this class method on_scheduler_entry is called for every thread before it starts participating
// in tbb::parallel_pipeline to ensure that locales are set correctly
//
// For tbb::parallel_pipeline, it seems that on_scheduler_entry is called for every layer and every filter.
// We ensure using thread-local storage that locales will be set to "C" just once for any participating thread.
class TBBLocalesSetter : public tbb::task_scheduler_observer
{
public:
    TBBLocalesSetter() { this->observe(true); }
    ~TBBLocalesSetter() override { this->observe(false); };
    void on_scheduler_entry(bool /* is_worker */) override { thread_data().tbb_worker_thread_set_c_locales(); }
};

} // namespace Luminary
