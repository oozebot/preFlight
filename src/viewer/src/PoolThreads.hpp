///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <atomic>
#include <cstddef>
#include <exception>
#include <functional>
#include <thread>
#include <vector>

namespace libvgcode
{

// The host's start hook, which set_thread_start_hook sets and each thread run_on_pool starts calls first
inline std::atomic<void (*)()> g_thread_start_hook{nullptr};

// Runs `work` on the calling thread and on up to `helpers` threads started for it, and returns once every one of them
// has finished, with the number of threads started. `work` gets true on the calling thread and false on a started
// one, and must be safe to call on all of them at once. Each started thread calls the host's start hook first. A
// thread that cannot be started is left out and the others share the work. An exception `work` throws on the calling
// thread is rethrown after the started threads have finished. This is the one place the library starts threads.
inline size_t run_on_pool(size_t helpers, const std::function<void(bool calling)> &work)
{
    std::vector<std::thread> pool;
    try
    {
        pool.reserve(helpers);
        for (size_t t = 0; t < helpers; ++t)
            pool.emplace_back(
                [&work]()
                {
                    if (void (*hook)() = g_thread_start_hook.load(std::memory_order_acquire))
                        hook();
                    work(false);
                });
    }
    catch (...)
    {
        // The threads started share the work with the calling thread
    }
    std::exception_ptr calling_error;
    try
    {
        work(true);
    }
    catch (...)
    {
        calling_error = std::current_exception();
    }
    for (std::thread &thread : pool)
        thread.join();
    if (calling_error)
        std::rethrow_exception(calling_error);
    return pool.size();
}

} // namespace libvgcode
