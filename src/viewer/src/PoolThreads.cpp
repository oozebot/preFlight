///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "PoolThreads.hpp"
#include "../include/ThreadStart.hpp"

namespace libvgcode
{

void set_thread_start_hook(void (*hook)())
{
    g_thread_start_hook.store(hook, std::memory_order_release);
}

} // namespace libvgcode
