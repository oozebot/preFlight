///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// The crash report's process-wide state and the functions its core and its platform backend call in each other.
// The state and collect() are defined in CrashCore.cpp. The backend (CrashReportWin.cpp on Windows) installs the
// handlers, runs the single-owner protocol, fills a FaultSource and calls collect(), and defines the functions the
// core calls back: the stack walk, the loader fallback of the module lookup, the module table's refresh, the
// capture of a caught C++ exception and the address the out-of-process dump reads. Only the crash report's own
// translation units include it.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>

#include "CrashCore.hpp"
#include "CrashOs.hpp"
#include "CrashReport.hpp"

namespace Luminary::crash::detail
{

// --- state -----------------------------------------------------------------------------------------

extern std::atomic<bool> g_installed;
extern std::atomic<bool> g_enabled;
extern std::atomic<bool> g_recovery_available;
extern std::atomic<bool> g_tainted;
extern std::atomic<uint32_t> g_owner;
extern std::atomic<bool> g_recovery_taken;
extern std::atomic<bool> g_recovery_requested;
extern std::atomic<bool> g_guard_report_pending;
extern std::atomic<uint32_t> g_guard_reports;
extern std::atomic<uint32_t> g_guard_owner_tid;
extern std::atomic<uint32_t> g_drawing; // DrawingScope frames open now

extern ProcessKind g_kind;
extern bool g_started_by_crash_restart;
extern uint32_t g_pid;
extern uint32_t g_main_tid;
extern uint32_t g_hw_threads;

// Our own handler functions, whose frames lead a synthesized context; recorded at install.
constexpr size_t kMaxHandlers = 8;
extern AddrRange g_handlers[kMaxHandlers];
extern size_t g_handler_count;
extern int64_t g_own_start;
extern std::atomic<const char *> g_phase;
extern int64_t g_qpc_freq;
extern int64_t g_install_tick;
extern uint64_t g_id_seed;
extern char g_allocator[32];
extern ModuleIdentity g_own_module;
extern std::atomic<int64_t> g_watchdog_extend;
extern std::atomic<int64_t> g_park_cap;
extern std::atomic<bool> g_in_recovery;

extern os::FileHandle g_pending_handle;
extern std::string g_pending_path;

extern SeqRing<ActionEntry, kUserRing> g_user_ring;
extern SeqRing<PipelineEntry, kPipelineRing> g_pipeline_ring;

extern ScopeSlot *g_slots;
extern size_t g_slot_count;

// Module table double buffer: the loaded modules sorted by base, refreshed on healthy threads so the crash
// path names a module without a loader call. Static, so the crash path reads it without allocating.
struct ModuleTableBuf
{
    std::atomic<uint32_t> seq{0}; // odd while being written
    std::atomic<uint32_t> count{0};
    ModuleIdentity entries[kModuleTableCap];
};
static_assert(std::is_trivially_destructible_v<ModuleTableBuf>, "the module table outlives DLL_PROCESS_DETACH");
extern ModuleTableBuf g_module_table[2];
extern std::atomic<uint32_t> g_module_table_active;
extern std::atomic<bool> g_module_refreshing;

// The crash-path counters, registered at install.
extern std::atomic<uint64_t> *g_c_losers;
extern std::atomic<uint64_t> *g_c_torn;
extern std::atomic<uint64_t> *g_c_slots_full;
extern std::atomic<uint64_t> *g_c_filter_replaced;
extern std::atomic<uint64_t> *g_c_partial;
extern std::atomic<uint64_t> *g_c_settings_overflow;
extern std::atomic<uint64_t> *g_c_guard_reports;
extern std::atomic<uint64_t> *g_c_guard_flush_skipped;
extern std::atomic<uint64_t> *g_c_guard_write_failed;
extern std::atomic<uint64_t> *g_c_guard_dropped;
extern std::atomic<uint64_t> *g_c_owner_taken_from_guard;
extern std::atomic<uint64_t> *g_c_pending_open_failed;
extern std::atomic<uint64_t> *g_c_apple_report_not_found;
extern std::atomic<uint64_t> *g_c_pending_skipped_debugger;
extern std::atomic<uint64_t> *g_c_module_fallback;
extern std::atomic<uint64_t> *g_c_module_unknown;
extern std::atomic<uint64_t> *g_c_module_refresh_skipped;
extern std::atomic<uint64_t> *g_c_module_refresh_failed;
extern std::atomic<uint64_t> *g_c_module_table_full;
extern std::atomic<uint64_t> *g_c_cpp_exception_guard;
extern std::atomic<uint64_t> *g_c_helper_launched;
extern std::atomic<uint64_t> *g_c_helper_spawn_failed;
extern std::atomic<uint64_t> *g_c_helper_timeout;

inline void bump(std::atomic<uint64_t> *c) noexcept
{
    if (c)
        c->fetch_add(1, std::memory_order_relaxed);
}

extern CaptureState g_capture;
extern char g_report[kReportCap];
extern std::atomic<size_t> g_report_len;
extern std::atomic<bool> g_report_done;
extern const char *g_settings_written_ptr;
extern size_t g_settings_written_len;
extern std::atomic<bool> g_dump_helper_running;

#if defined(PREFLIGHT_TEST_HOOKS)
extern volatile bool g_test_capture_fault;
#endif

#if defined(__linux__) || defined(__APPLE__)
// The jump point of the capture stage running on this thread (CRASH_STAGE): a fault inside the stage returns here.
extern thread_local sigjmp_buf g_stage_jmp;
// The name of the capture stage running on this thread, nullptr outside every stage.
extern thread_local const char *g_stage_name;
#endif

inline void copy_str(char *dst, size_t cap, const char *src) noexcept
{
    size_t i = 0;
    for (; src && i + 1 < cap && src[i]; ++i)
        dst[i] = src[i];
    dst[i] = '\0';
}

// --- defined by the core ---------------------------------------------------------------------------

// The parked owner's current watchdog deadline, in ticks: 60 s after the last heartbeat (or the park), never past
// the cap; once the recovery has started, the flat deadline recovery_started() set. 0 while no owner is parked.
int64_t park_deadline() noexcept;

// True when the fault is in one of kAllocatorModules, so recovery must not be attempted.
bool fault_in_allocator() noexcept;

// Whether this fault, on a GUI process, waits for the UI to recover, or writes and ends at once.
bool should_wait_for_recovery(uint32_t fault_tid) noexcept;

// The guard's capture or flush gives the owner back, unless a loser has taken it over.
void release_guard_owner(uint32_t tid) noexcept;

// A C++ exception a catch block hands to the capture: its type name and what() text, copied into the capture once
// the owner is held, so two catching threads never share a buffer; `captured` says this thread took the capture.
struct CaughtException
{
    const char *type = nullptr;
    const char *what = nullptr;
    bool captured = false;
};

// Fills g_capture from the live state and `src`, each stage under CRASH_STAGE. `synthetic` marks a context
// captured inside our own handler, whose leading handler and runtime frames are skipped; `caught`, when set, names
// the C++ exception a catch block handed over.
void collect(const FaultSource &src, bool is_guard, bool synthetic, CaughtException *caught) noexcept;

// --- defined by the platform backend ---------------------------------------------------------------

// The stack stage's walk from the fault's context in `src`: return addresses into `out`, the count returned and
// the stop reason in `stop`. Runs inside the stack stage.
size_t walk_fault_stack(const FaultSource &src, uint64_t *out, size_t cap, WalkStop &stop) noexcept;

// The module holding `addr` when the module table has none: a module loaded after the last refresh, or a torn
// buffer. Calls no loader function. False when the platform has no such fallback or no module holds `addr`.
bool module_from_loader(uint64_t addr, ModuleIdentity &out) noexcept;

// Off the crash path only: fills the inactive buffer of the module table with the loaded modules and makes it
// the active one. A refresh that finds another one running skips.
void refresh_module_table() noexcept;

// A caught C++ exception through the owner protocol, its stack starting at the catch site. The guard path returns
// once the report is in the pending file; the other ends the process and returns only when the capture declined.
// True when this thread took the capture.
bool capture_caught(bool is_guard, const char *type, const char *what) noexcept;

// The address of the fault record the out-of-process dump reads in this process, or 0 when there is none.
uint64_t exception_pointers_address() noexcept;

} // namespace Luminary::crash::detail
