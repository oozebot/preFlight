///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "DebugOutput.hpp"

#include "luminary/platform/concurrency/Thread.hpp"

namespace Luminary
{

void DbgFlusher::start()
{
    if (m_started.exchange(true))
        return; // start once
    m_thread = start_thread("pf_dbg_flush",
                            [this]
                            {
                                while (!m_stop.load(std::memory_order_relaxed))
                                {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(DBG_FLUSH_INTERVAL_MS));
                                    std::fflush(stdout);
                                }
                            });
}

} // namespace Luminary
