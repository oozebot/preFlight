///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Oleksandra Iushchenko @YuSanka, Vojtěch Bubník @bubnikv, Filip Sykala @Jony01, David Kocík @kocikdav, Enrico Turri @enricoturri1966, Tomáš Mészáros @tamasmeszaros, Lukáš Matěna @lukasmatena, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2019 Sijmen Schoon
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <optional>

// The worker-count policy: the cap the CLI and the preferences set, and the call that applies it to
// the TBB thread pool. Empty means all the hardware threads. The definition of enforce_thread_count
// is in Thread.cpp, beside the thread_local worker state it sizes; these two declarations are a
// header of their own because Thread.hpp's own API needs boost/thread.hpp, and on Windows that
// reaches windows.h, which the callers of this policy must not be made to pay for.
namespace Luminary
{

inline std::optional<std::size_t> thread_count;
extern void enforce_thread_count(std::size_t count);
// The parallelism a parallel loop gets: the arena's concurrency, bounded by the active cap or, before the first
// slice enforces a configured cap, by that cap
extern std::size_t tbb_parallelism();
// Registers every TBB worker that enters the main thread's arena with the crash report from now on. It is called on
// the main thread once the start's thread settings are applied, because the arena it creates keeps the concurrency it
// starts with. A call on another thread, or a second call, does nothing. Defined in Thread.cpp.
extern void register_main_thread_pool();

} // namespace Luminary
