///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's core, the same on every platform: the process-wide state (the breadcrumb rings, the
// per-thread activity table, the settings double buffer, the module table, the counters, the taint and recovery
// state, the capture and report buffers), collect(), and the public functions that need no platform call beyond
// os::: the breadcrumbs, the activity scopes, the settings publication, the phase, the taint and recovery queries,
// the guard report's flush and the entry points for a caught C++ exception. The capture touches only this static
// state, takes no lock, allocates nothing and calls no printf-family, file-creation or loader function: it names
// modules from the table the backend refreshes on healthy threads and takes the fault's platform facts from the
// FaultSource the backend filled. Every capture stage runs under CRASH_STAGE, so a fault inside the capture yields
// "capture partial at <stage>" and the rest of the report.

#include "CrashState.hpp"
#include "CrashFilesInternal.hpp"
#include "CrashReport.hpp"
#include "luminary/platform/concurrency/WorkerPolicy.hpp"

#include "PreFlightVersion.h"

#include <cstring>
#include <string>

namespace Luminary::crash
{

using namespace detail;

namespace detail
{

// --- static state ----------------------------------------------------------------------------------

std::atomic<bool> g_installed{false};
std::atomic<bool> g_enabled{true};             // the PREFLIGHT_NO_CRASH_REPORT off switch clears this
std::atomic<bool> g_recovery_available{false}; // the UI timer sets this on its first tick
std::atomic<bool> g_tainted{false};
std::atomic<uint32_t> g_owner{0}; // the winning thread id, 0 when free
std::atomic<bool> g_recovery_taken{false};
std::atomic<bool> g_recovery_requested{false};   // the owner has written its report and waits for the GUI
std::atomic<bool> g_guard_report_pending{false}; // the guard captured a report that is not in the crash folder yet
std::atomic<uint32_t> g_guard_reports{0};        // guard reports written, numbering their files
std::atomic<uint32_t> g_guard_owner_tid{0};      // the owner is the guard's capture or flush on this thread
std::atomic<uint32_t> g_drawing{0};              // DrawingScope frames open now

ProcessKind g_kind = ProcessKind::Gui;
bool g_started_by_crash_restart = false;
uint32_t g_pid = 0;
uint32_t g_main_tid = 0;
uint32_t g_hw_threads = 0; // cached at install; the crash path never queries it

// Our own handler functions, whose frames lead a synthesized context; recorded at install.
AddrRange g_handlers[kMaxHandlers];
size_t g_handler_count = 0;
int64_t g_own_start = 0;
std::atomic<const char *> g_phase{"startup"}; // "running" once set_phase_running(); a literal, no alloc
int64_t g_qpc_freq = 0;                       // QueryPerformanceFrequency, cached at install
int64_t g_install_tick = 0;                   // QPC at install, for the restart-protection window
uint64_t g_id_seed = 0;                       // random, taken at install; the crash ID mixes it in
char g_allocator[32] = {0};                   // PREFLIGHT_ALLOCATOR, read once at install, not on the crash path
ModuleIdentity g_own_module;                  // our own module's identity, read once at install
std::atomic<int64_t> g_watchdog_extend{0};    // QPC of the UI's last recovery heartbeat; extends the park
std::atomic<int64_t> g_park_cap{0};           // QPC at which the parked owner's watchdog ends at the latest; 0 before
std::atomic<bool> g_in_recovery{false};       // set by recovery_started(): g_park_cap is then a flat deadline

os::FileHandle g_pending_handle = os::invalid_file();
std::string g_pending_path;

// Breadcrumb rings. Trivially constructed statics, lock-free, per-entry seqlock.
SeqRing<ActionEntry, kUserRing> g_user_ring;
SeqRing<PipelineEntry, kPipelineRing> g_pipeline_ring;

// Activity table, allocated at install.
ScopeSlot *g_slots = nullptr;
size_t g_slot_count = 0;

ModuleTableBuf g_module_table[2];
std::atomic<uint32_t> g_module_table_active{UINT32_MAX}; // UINT32_MAX until the first refresh
std::atomic<bool> g_module_refreshing{false};            // one refresh at a time; another skips

// Crash-path counters: static atomics registered in the DbgCounters registry at install (sticky), so
// they appear in the [COUNTER] block and are bumped lock-free from the crash path.
std::atomic<uint64_t> *g_c_losers = nullptr;
std::atomic<uint64_t> *g_c_torn = nullptr;
std::atomic<uint64_t> *g_c_slots_full = nullptr;
std::atomic<uint64_t> *g_c_filter_replaced = nullptr;
std::atomic<uint64_t> *g_c_partial = nullptr;
std::atomic<uint64_t> *g_c_settings_overflow = nullptr;
std::atomic<uint64_t> *g_c_guard_reports = nullptr;          // guard reports written into the crash folder
std::atomic<uint64_t> *g_c_guard_flush_skipped = nullptr;    // a guard report another fault's owner kept out
std::atomic<uint64_t> *g_c_guard_write_failed = nullptr;     // a guard report the crash folder did not take
std::atomic<uint64_t> *g_c_guard_dropped = nullptr;          // a guard report a real fault's report replaced
std::atomic<uint64_t> *g_c_owner_taken_from_guard = nullptr; // a loser that took the owner from the guard
std::atomic<uint64_t> *g_c_pending_open_failed = nullptr;    // the pending file could not be opened at install
// Apple's report for a crash was not found within the window (macOS)
std::atomic<uint64_t> *g_c_apple_report_not_found = nullptr;
// No pending file was opened: the process started under a debugger
std::atomic<uint64_t> *g_c_pending_skipped_debugger = nullptr;
std::atomic<uint64_t> *g_c_module_fallback = nullptr;        // a module named through the loader's list
std::atomic<uint64_t> *g_c_module_unknown = nullptr;         // an address in no module
std::atomic<uint64_t> *g_c_module_refresh_skipped = nullptr; // a refresh that found another one running
std::atomic<uint64_t> *g_c_module_refresh_failed = nullptr;  // a refresh whose enumeration failed
std::atomic<uint64_t> *g_c_module_table_full = nullptr;      // a refresh that left modules past the cap out
std::atomic<uint64_t> *g_c_cpp_exception_guard = nullptr;    // a caught C++ exception captured as a guard report
std::atomic<uint64_t> *g_c_helper_launched = nullptr;        // a dump-only helper started
std::atomic<uint64_t> *g_c_helper_spawn_failed = nullptr;    // a dump-only helper that could not be started
std::atomic<uint64_t> *g_c_helper_timeout = nullptr;         // a dump-only helper that did not end within its wait

// The captured state and the formatted report: both written on the crash path, both trivially destructible so
// they survive DLL_PROCESS_DETACH.
CaptureState g_capture;
char g_report[kReportCap];
std::atomic<size_t> g_report_len{0};
std::atomic<bool> g_report_done{false}; // the report is on disk (and on stderr for the console)
const char *g_settings_written_ptr = nullptr;
size_t g_settings_written_len = 0;
std::atomic<bool> g_dump_helper_running{false};

#if defined(PREFLIGHT_TEST_HOOKS)
volatile bool g_test_capture_fault = false; // the capture_fault kind forces one stage to fault
#endif

#if defined(__linux__) || defined(__APPLE__)
thread_local sigjmp_buf g_stage_jmp;             // set by each CRASH_STAGE on the capturing thread
thread_local const char *g_stage_name = nullptr; // the stage running on this thread, a literal
#endif

} // namespace detail

namespace
{

// The parked owner's watchdog once the UI's recovery has started: this long from its start, whatever the fault's
// age. It bounds only a recovery step that blocks (the recovery ends the process itself), so it must cover the
// slowest recovery copy of a large project. Safe range 60 to 600.
constexpr int64_t kRecoveryCapSeconds = 180;

// The owner waits this long before its counters snapshot, so the threads that faulted in the same burst have
// counted themselves as losers: threads of one burst reach the filter up to a few milliseconds apart (eight
// measured at 0.02 to 2.5 ms after the first). Safe range 0 to 100.
constexpr uint32_t kLoserSettleMs = 10;

thread_local ScopeSlot *t_slot = nullptr; // constant-initialised POD; the hot path reads only this

struct SlotReleaser
{
    ~SlotReleaser()
    {
        // The main thread keeps its slot and its name until the process ends, because its thread_local destructors run
        // before the static destructors and a fault in one of those must still find it registered
        if (os::current_tid() == g_main_tid)
            return;
        if (t_slot)
        {
            t_slot->depth.store(0, std::memory_order_relaxed);
            t_slot->owner_tid.store(0, std::memory_order_release);
            t_slot = nullptr;
        }
    }
};
thread_local SlotReleaser t_releaser; // touched only at claim time, so it never lands in the hot path

// Settings double buffer.
struct SettingsBuf
{
    std::atomic<uint32_t> seq{0}; // odd while being written
    std::atomic<uint32_t> len{0};
    std::atomic<int64_t> slice{0};
    char data[kSettingsCap];
};
SettingsBuf g_settings[2];
std::atomic<uint32_t> g_settings_active{UINT32_MAX};
std::atomic<uint32_t> g_settings_writes{0};
std::atomic<bool> g_settings_overflow{false};

ScopeSlot *claim_slot() noexcept
{
    if (t_slot)
        return t_slot;
    if (!g_slots)
        return nullptr;
    const uint32_t tid = os::current_tid();
    for (size_t i = 0; i < g_slot_count; ++i)
    {
        uint32_t expected = 0;
        if (g_slots[i].owner_tid.compare_exchange_strong(expected, tid, std::memory_order_acq_rel))
        {
            (void) &t_releaser; // force the releaser's lazy init now, off the hot path
            g_slots[i].depth.store(0, std::memory_order_relaxed);
            g_slots[i].name[0] = '\0';
            t_slot = &g_slots[i];
            return t_slot;
        }
    }
    bump(g_c_slots_full);
    return nullptr;
}

// --- module table ----------------------------------------------------------------------------------

enum class TableRead
{
    Hit,
    Miss, // no entry holds the address, or no refresh has run
    Torn, // the buffer was being written
};

// The active buffer's entry holding `addr`, copied into `out` under the buffer's seqlock.
TableRead lookup_module_table(uint64_t addr, ModuleIdentity &out) noexcept
{
    const uint32_t idx = g_module_table_active.load(std::memory_order_acquire);
    if (idx > 1)
        return TableRead::Miss;
    const ModuleTableBuf &b = g_module_table[idx];
    const uint32_t s1 = b.seq.load(std::memory_order_acquire);
    if (s1 & 1u)
        return TableRead::Torn;
    const uint32_t count = b.count.load(std::memory_order_acquire);
    const int i = find_module(b.entries, count < kModuleTableCap ? count : kModuleTableCap, addr);
    if (i >= 0)
        out = b.entries[i];
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b.seq.load(std::memory_order_acquire) != s1)
        return TableRead::Torn;
    return i >= 0 ? TableRead::Hit : TableRead::Miss;
}

// --- capture ---------------------------------------------------------------------------------------

// Appends a module to the capture's list, once per base. -1 when the list is full.
int add_module(const ModuleIdentity &m) noexcept
{
    for (size_t i = 0; i < g_capture.module_count; ++i)
        if (g_capture.modules[i].base == m.base)
            return (int) i;
    if (g_capture.module_count >= kMaxModules)
        return -1;
    const int idx = (int) g_capture.module_count;
    g_capture.modules[idx] = m;
    g_capture.module_count = g_capture.module_count + 1;
    return idx;
}

// The capture's module index for `addr`: a module the capture already names, else the module table, else the
// backend's loader fallback. No loader function. -1 when no module holds `addr` or the list is full.
int module_of_address(uint64_t addr) noexcept
{
    for (size_t i = 0; i < g_capture.module_count; ++i)
        if (addr - g_capture.modules[i].base < g_capture.modules[i].size)
            return (int) i;
    ModuleIdentity found;
    const TableRead in_table = lookup_module_table(addr, found);
    if (in_table == TableRead::Torn)
        bump(g_c_torn);
    if (in_table != TableRead::Hit)
    {
        // A module loaded after the last refresh, or a torn buffer
        if (!module_from_loader(addr, found))
        {
            bump(g_c_module_unknown); // the frame prints as a raw address
            return -1;
        }
        bump(g_c_module_fallback);
    }
    return add_module(found);
}

void set_partial(const char *stage) noexcept
{
    if (!g_capture.partial_stage[0])
    {
        copy_str(g_capture.partial_stage, sizeof(g_capture.partial_stage), stage);
        bump(g_c_partial);
    }
}

void snapshot_settings() noexcept
{
    g_settings_written_ptr = nullptr;
    g_settings_written_len = 0;
    const uint32_t idx = g_settings_active.load(std::memory_order_acquire);
    g_capture.settings_overflowed = g_settings_overflow.load(std::memory_order_relaxed);
    if (idx > 1)
        return; // no complete buffer (never published, or invalidated by an overflow): no .ini
    const SettingsBuf &b = g_settings[idx];
    const uint32_t s1 = b.seq.load(std::memory_order_acquire);
    if (s1 & 1u)
        return; // being written
    const uint32_t len = b.len.load(std::memory_order_acquire);
    const int64_t slice = b.slice.load(std::memory_order_acquire);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b.seq.load(std::memory_order_acquire) != s1)
        return; // torn
    if (len == 0 || len > kSettingsCap)
        return;
    g_capture.settings_complete = true;
    g_capture.settings_slice_time = slice;
    g_settings_written_ptr = b.data;
    g_settings_written_len = len;
}

// Appends the row of slot `i`, owned by `owner`.
void add_slot_row(size_t i, uint32_t owner, uint32_t fault_tid) noexcept
{
    ThreadRec &t = g_capture.threads[g_capture.thread_count];
    t = ThreadRec{};
    t.tid = owner;
    t.is_fault = owner == fault_tid;
    copy_str(t.name, sizeof(t.name), g_slots[i].name);
    bool torn = false;
    t.scope_count = g_slots[i].snapshot(t.scopes, t.total_depth, torn);
    t.torn = torn;
    g_capture.thread_count = g_capture.thread_count + 1;
}

void snapshot_threads(uint32_t fault_tid) noexcept
{
    // Takes the faulting thread's row first, so it is never lost when more slots are owned than the report has rows
    bool fault_has_row = false;
    for (size_t i = 0; fault_tid != 0 && i < g_slot_count; ++i)
    {
        if (g_slots[i].owner_tid.load(std::memory_order_acquire) == fault_tid)
        {
            add_slot_row(i, fault_tid, fault_tid);
            fault_has_row = true;
            break;
        }
    }
    if (!fault_has_row)
    {
        ThreadRec &t = g_capture.threads[g_capture.thread_count];
        t = ThreadRec{};
        t.tid = fault_tid;
        t.is_fault = true;
        if (t_slot)
            copy_str(t.name, sizeof(t.name), t_slot->name);
        g_capture.thread_count = g_capture.thread_count + 1;
    }
    for (size_t i = 0; i < g_slot_count && g_capture.thread_count < kMaxThreads; ++i)
    {
        const uint32_t owner = g_slots[i].owner_tid.load(std::memory_order_acquire);
        if (owner == 0 || owner == fault_tid)
            continue;
        add_slot_row(i, owner, fault_tid);
    }
}

} // namespace

namespace detail
{

int64_t park_deadline() noexcept
{
    if (g_in_recovery.load(std::memory_order_acquire))
        return g_park_cap.load(std::memory_order_acquire);
    const int64_t cap = g_park_cap.load(std::memory_order_acquire);
    if (cap == 0)
        return 0;
    const int64_t deadline = g_watchdog_extend.load(std::memory_order_acquire) + 60 * g_qpc_freq;
    return deadline < cap ? deadline : cap;
}

// True when the fault is in one of kAllocatorModules (the allocator, or the module holding the heap code, for
// anything there), so recovery must not be attempted: it would run on the damaged heap. Terminating on any fault
// in the heap's module costs only the recovery copy.
bool fault_in_allocator() noexcept
{
    if (g_capture.fault_module < 0 || size_t(g_capture.fault_module) >= g_capture.module_count)
        return false;
    const char *f = g_capture.modules[g_capture.fault_module].file;
    auto eq = [](const char *a, const char *b)
    {
        // ASCII lower-case by hand, so no C library locale function runs on the handler path
        auto lower = [](unsigned char c)
        {
            return c >= 'A' && c <= 'Z' ? (unsigned char) (c + 32) : c;
        };
        for (; *a && *b; ++a, ++b)
            if (lower((unsigned char) *a) != lower((unsigned char) *b))
                return false;
        return *a == *b;
    };
    for (const char *allocator : kAllocatorModules)
        if (eq(f, allocator))
            return true;
    return false;
}

// Fills g_capture from the live state and the fault's platform facts in `src`. Each stage under its own
// CRASH_STAGE. `synthetic` marks a context captured inside our own handler, whose leading handler and runtime
// frames are skipped; `caught`, when set, names the C++ exception a catch block handed over.
void collect(const FaultSource &src, bool is_guard, bool synthetic, CaughtException *caught) noexcept
{
    // Cleared in place, so the crash path builds no temporary of this size on its stack; the void cast marks the
    // memset of a type with member initialisers as deliberate.
    std::memset(static_cast<void *>(&g_capture), 0, sizeof(g_capture));
    g_capture.fault_module = -1; // memset cleared the -1 default; restore it

    // header
    g_capture.pid = g_pid;
    g_capture.kind = g_kind;
    g_capture.hw_threads = g_hw_threads;
    copy_str(g_capture.version, sizeof(g_capture.version), PREFLIGHT_VERSION);
    copy_str(g_capture.build_id, sizeof(g_capture.build_id), PREFLIGHT_BUILD_ID);
    copy_str(g_capture.config, sizeof(g_capture.config), PREFLIGHT_BUILD_TYPE);
    // The allocator and the own module are read once at install; the crash path reads neither the
    // environment (the PEB lock, process-heap buffers) nor the loader for them.
    copy_str(g_capture.allocator, sizeof(g_capture.allocator), g_allocator[0] ? g_allocator : "crt");
    copy_str(g_capture.phase, sizeof(g_capture.phase), g_phase.load(std::memory_order_acquire));
    // An open frame of the 3D view is the fault's context on the UI thread, which draws it, or on a thread preFlight
    // did not create (a driver's); a fault on a preFlight worker meanwhile is not the frame's
    g_capture.drawing = g_drawing.load(std::memory_order_acquire) != 0 && (src.tid == g_main_tid || t_slot == nullptr);
    // A driver's own thread can fault just outside an open frame; the next launch cannot rule out drawing for it
    g_capture.foreign_thread = src.tid != g_main_tid && t_slot == nullptr;
    g_capture.fault_tick = src.tick;
    g_capture.qpc_freq = g_qpc_freq;
    g_capture.fault_tid = src.tid;
    make_crash_id(g_id_seed, uint64_t(g_capture.fault_tick), g_pid, g_capture.fault_tid, g_capture.crash_id);
    if (src.have_utc)
    {
        for (int k = 0; k < 6; ++k)
            g_capture.utc[k] = src.utc[k];
        g_capture.have_utc = true;
    }
    if (t_slot)
        copy_str(g_capture.thread_name, sizeof(g_capture.thread_name), t_slot->name);
    g_capture.handled_by_guard = is_guard;

    // Our own module, read once at install, is always module 0, so the signature can find it. No loader
    // call on the crash path.
    if (g_own_module.base)
    {
        g_capture.modules[0] = g_own_module;
        g_capture.module_count = 1;
        g_capture.own_base = g_own_module.base;
        g_capture.own_size = g_own_module.size;
    }

    // exception
    CRASH_STAGE("exception", {
        g_capture.code = src.code;
        copy_str(g_capture.code_name, sizeof(g_capture.code_name), src.code_name);
        g_capture.fault_addr = src.fault_addr;
        if (src.has_access)
        {
            g_capture.has_access = true;
            g_capture.access_kind = src.access_kind;
            g_capture.access_target = src.access_target;
        }
        if (src.cpp_type[0])
            copy_str(g_capture.cpp_type, sizeof(g_capture.cpp_type), src.cpp_type);
        g_capture.fault_module = module_of_address(g_capture.fault_addr);
        if (g_capture.fault_module >= 0)
            g_capture.fault_offset = g_capture.fault_addr - g_capture.modules[g_capture.fault_module].base;
    })

    // A caught exception's type and what text, copied into the capture's own buffers
    if (caught)
    {
        CRASH_STAGE("caught", {
            copy_str(g_capture.cpp_type, sizeof(g_capture.cpp_type), caught->type);
            copy_exception_text(g_capture.cpp_what, sizeof(g_capture.cpp_what), caught->what);
        })
        g_capture.caught = true;
        caught->captured = true;
    }

    // stack walk
    CRASH_STAGE("stack", {
        uint64_t frames[kMaxFrames];
        const size_t n = walk_fault_stack(src, frames, kMaxFrames, g_capture.walk_stop);
        for (size_t i = 0; i < n; ++i)
        {
            FrameRec &f = g_capture.frames[i];
            f.addr = frames[i];
            f.module_index = module_of_address(frames[i]);
            if (f.module_index >= 0)
                f.offset = frames[i] - g_capture.modules[f.module_index].base;
        }
        g_capture.frame_count = n;
    })

    // A context captured inside our own handler starts with the handler's and the runtime's frames
    // (raise, abort, _purecall, _invalid_parameter): drop them so the stack and the signature start at
    // the caller.
    if (synthetic)
    {
        CRASH_STAGE("handler-frames",
                    { drop_leading_frames(g_capture, count_runtime_frames(g_capture, g_handlers, g_handler_count)); })
    }

    // threads and activity
    CRASH_STAGE("threads", { snapshot_threads(g_capture.fault_tid); })

    // user-action ring (newest first)
    CRASH_STAGE("actions", {
        uint64_t torn = 0;
        g_capture.action_count = g_user_ring.read_window(g_user_ring.write_pos(), kUserRing, g_capture.actions,
                                                         kUserRing, torn);
        for (uint64_t k = 0; k < torn; ++k)
            bump(g_c_torn);
    })

    // pipeline ring
    CRASH_STAGE("pipeline", {
        uint64_t torn = 0;
        // The whole ring: the report prints the newest 32, the running-steps list reads them all.
        g_capture.pipeline_count = g_pipeline_ring.read_window(g_pipeline_ring.write_pos(), kPipelineRing,
                                                               g_capture.pipeline, kPipelineRing, torn);
        for (uint64_t k = 0; k < torn; ++k)
            bump(g_c_torn);
    })

    // settings
    CRASH_STAGE("settings", { snapshot_settings(); })

#if defined(PREFLIGHT_TEST_HOOKS)
    // A forced stage fault, to prove the per-stage guard yields "capture partial at <stage>".
    CRASH_STAGE("test", {
        if (g_test_capture_fault)
        {
            // The address is read from a volatile, so the compiler sees no constant out-of-bounds access
            static volatile uintptr_t bad_address = 1;
            volatile int *bad = reinterpret_cast<volatile int *>(bad_address);
            volatile int sink = *bad;
            (void) sink;
        }
    })
#endif

    // A plain kernel wait (no lock, no allocation), so the report counts the threads that faulted with the owner.
    // The guard filter pays it too, once per handled fault, which is acceptable.
    os::sleep_ms(kLoserSettleMs);

    // counters snapshot
    g_capture.c_losers = g_c_losers ? g_c_losers->load() : 0;
    g_capture.c_torn = g_c_torn ? g_c_torn->load() : 0;
    g_capture.c_slots_full = g_c_slots_full ? g_c_slots_full->load() : 0;
    g_capture.c_filter_replaced = g_c_filter_replaced ? g_c_filter_replaced->load() : 0;
    g_capture.c_module_fallback = g_c_module_fallback ? g_c_module_fallback->load() : 0;
    g_capture.c_module_unknown = g_c_module_unknown ? g_c_module_unknown->load() : 0;

    g_capture.signature = compute_signature(g_capture);
}

// Decides whether this fault, on a GUI process, waits for the UI to recover, or writes and ends at
// once. Everything that is not a recoverable non-UI preFlight-thread fault ends at once.
bool should_wait_for_recovery(uint32_t fault_tid) noexcept
{
    if (g_kind == ProcessKind::Console)
        return false; // the console (and start-up, shutdown) writes and ends at once; the viewer recovers
    if (!g_recovery_available.load(std::memory_order_acquire))
        return false;
    if (g_started_by_crash_restart)
    {
        // An instance started by a crash restart does not restart again, so a fault right after the restart
        // cannot loop. The protection expires after a few minutes, so a long-lived session recovers normally.
        const int64_t elapsed = g_qpc_freq > 0 ? (os::monotonic_tick() - g_install_tick) / g_qpc_freq : 0;
        if (elapsed < 300)
            return false;
    }
    if (fault_tid == g_main_tid)
        return false; // the UI thread does not park; it drives recovery
    if (t_slot == nullptr)
        return false; // a thread preFlight did not register (foreign thread)
    if (g_capture.code == 0xC0000374 || fault_in_allocator())
        return false; // heap corruption or an allocator fault: the recovery would need the damaged heap
    return true;
}

// The guard's capture or flush gives the owner back, unless a loser has taken it over.
void release_guard_owner(uint32_t tid) noexcept
{
    g_guard_owner_tid.store(0, std::memory_order_release);
    uint32_t mine = tid;
    g_owner.compare_exchange_strong(mine, 0, std::memory_order_acq_rel);
}

} // namespace detail

// --- public API ------------------------------------------------------------------------------------

namespace
{

// The phase clean_exit() sets: its own array, so cancel_clean_exit() can tell it from a phase set since. Writable,
// so no linker folds it with an equal literal.
char g_clean_exit_phase[] = "shutdown";
std::atomic<bool> g_clean_exit_done{false};  // clean_exit() has been called; cancel_clean_exit() clears it
std::atomic<bool> g_clean_exit_acted{false}; // clean_exit() marked the file "exiting" and nothing has undone it
std::atomic<const char *> g_phase_before_exit{nullptr}; // the phase clean_exit() replaced

} // namespace

void clean_exit()
{
    // Called by the GUI's exit and again by the command line's return: only the first call acts, until
    // cancel_clean_exit() undoes it
    if (!g_enabled.load() || g_clean_exit_done.exchange(true))
        return;
    // A tainted process, or one that has already written a report, keeps its pending file: the report and
    // the recovery it drives must survive the exit (the close prompts run before this).
    if (g_tainted.load(std::memory_order_acquire) || g_report_done.load(std::memory_order_acquire))
        return;
    // A clean exit: mark the file "exiting" and keep its handle open, so a fault in the rest of the teardown
    // (static destructors, driver unload) still writes its report into it, phase shutdown. The next launch
    // deletes an "exiting" file that holds no report, silently.
    g_phase_before_exit.store(g_phase.exchange(g_clean_exit_phase, std::memory_order_acq_rel),
                              std::memory_order_release);
    set_pending_state(g_pending_handle, detail::kStateExiting);
    g_clean_exit_acted.store(true, std::memory_order_release);
}

void cancel_clean_exit()
{
    // Only an exit clean_exit() marked is undone, once
    if (!g_clean_exit_acted.exchange(false, std::memory_order_acq_rel))
        return;
    // The phase it replaced comes back, unless the phase has been set again since
    const char *before = g_phase_before_exit.load(std::memory_order_acquire);
    const char *expected = g_clean_exit_phase;
    if (before != nullptr)
        g_phase.compare_exchange_strong(expected, before, std::memory_order_acq_rel);
    // A fault captured since keeps the state its report wrote
    if (!g_tainted.load(std::memory_order_acquire) && !g_report_done.load(std::memory_order_acquire))
        set_pending_state(g_pending_handle, detail::kStateOpen);
    g_clean_exit_done.store(false, std::memory_order_release);
}

namespace
{

// Writes `state` into the pending file unless the crash report is off, no file is open, the caller is a forked
// child, or a fault or a clean exit owns the file.
EndMark mark_end(char state) noexcept
{
    if (!g_enabled.load(std::memory_order_acquire))
        return EndMark::NotEnabled;
    if (g_pending_handle == os::invalid_file())
        return EndMark::NoMarker;
    // A child forked from this process shares the file but is not the session
    if (g_pid != 0 && os::current_pid() != g_pid)
        return EndMark::OtherProcess;
    // A fault owns the file: the next launch shows its report, or the bare marker of a capture that never finished
    if (g_tainted.load(std::memory_order_acquire) || g_report_done.load(std::memory_order_acquire) ||
        g_owner.load(std::memory_order_acquire) != 0 || g_guard_report_pending.load(std::memory_order_acquire))
        return EndMark::FaultPending;
    if (g_clean_exit_acted.load(std::memory_order_acquire))
        return EndMark::Exiting;
    set_pending_state(g_pending_handle, state);
    return EndMark::Marked;
}

} // namespace

EndMark mark_ended_by_request() noexcept
{
    return mark_end(detail::kStateEndedByRequest);
}

EndMark mark_display_lost() noexcept
{
    return mark_end(detail::kStateDisplayLost);
}

void note_action(Action action, int64_t a)
{
    if (!g_enabled.load(std::memory_order_relaxed))
        return;
    g_user_ring.push(ActionEntry{os::monotonic_tick(), a, uint16_t(action)});
}

void note_pipeline(const char *what_literal, int bed, uint64_t object_id, int64_t a)
{
    if (!g_enabled.load(std::memory_order_relaxed))
        return;
    g_pipeline_ring.push(PipelineEntry{os::monotonic_tick(), a, what_literal, object_id, bed});
}

Scope::Scope(const char *what_literal, int bed, uint64_t object_id) noexcept
{
    ScopeSlot *slot = claim_slot();
    if (slot)
    {
        slot->push(what_literal, bed, object_id);
        m_pushed = true;
    }
}

Scope::~Scope() noexcept
{
    if (m_pushed && t_slot)
        t_slot->pop();
}

void set_thread_name(const char *name)
{
    if (!g_enabled.load(std::memory_order_relaxed))
        return;
    ScopeSlot *slot = claim_slot();
    if (slot)
        slot->set_name(name);
}

DrawingScope::DrawingScope() noexcept
{
    g_drawing.fetch_add(1, std::memory_order_release);
}

DrawingScope::~DrawingScope() noexcept
{
    g_drawing.fetch_sub(1, std::memory_order_release);
}

// --- settings scrub --------------------------------------------------------------------------------

namespace
{

// One token of the config encoder's text. A backslash is written as two, a line break as \n or \r and a quote
// inside a quoted list item as \"; a lone backslash before any other character stands for itself.
enum class EscKind : uint8_t
{
    Char,
    Backslash,
    Break,
    Quote,
};

struct EscToken
{
    EscKind kind;
    size_t len;
};

EscToken esc_token_at(std::string_view s, size_t k)
{
    if (s[k] == '\\' && k + 1 < s.size())
    {
        const char next = s[k + 1];
        if (next == '\\')
            return {EscKind::Backslash, 2};
        if (next == 'n' || next == 'r')
            return {EscKind::Break, 2};
        if (next == '"')
            return {EscKind::Quote, 2};
    }
    return {s[k] == '\\' ? EscKind::Backslash : EscKind::Char, 1};
}

bool is_ascii_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_ascii_alnum(char c)
{
    return is_ascii_alpha(c) || (c >= '0' && c <= '9');
}

bool is_ascii_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

// The index just past the first separator of a directory path root that starts at token k, or 0 when none does.
// prev is the start of the token before k, npos at the start of the text. After a backslash token no UNC root
// starts: the root of a run of backslashes is its first one.
size_t path_root_end(std::string_view s, size_t k, size_t prev)
{
    const size_t n = s.size();
    if (k >= n)
        return 0;
    const EscToken t = esc_token_at(s, k);
    const bool has_prev = prev != std::string_view::npos;
    const bool after_backslash = has_prev && esc_token_at(s, prev).kind == EscKind::Backslash;
    const bool after_alnum = has_prev && esc_token_at(s, prev).kind == EscKind::Char && is_ascii_alnum(s[prev]);
    // A drive root: a letter that ends no word, a colon and a backslash or slash; a URL's scheme is no drive
    if (t.kind == EscKind::Char && is_ascii_alpha(s[k]) && !after_alnum && k + 2 < n && s[k + 1] == ':')
    {
        const EscToken sep = esc_token_at(s, k + 2);
        if (sep.kind == EscKind::Backslash || s[k + 2] == '/')
            return k + 2 + sep.len;
        return 0;
    }
    // A UNC root: two backslashes or more, followed by neither a space nor a line break
    if (t.kind == EscKind::Backslash && !after_backslash)
    {
        size_t j = k;
        size_t count = 0;
        while (j < n && esc_token_at(s, j).kind == EscKind::Backslash)
        {
            j += esc_token_at(s, j).len;
            ++count;
        }
        if (count < 2 || j >= n)
            return 0;
        const EscToken next = esc_token_at(s, j);
        if (next.kind == EscKind::Break || (next.kind == EscKind::Char && is_ascii_space(s[j])))
            return 0;
        return j;
    }
    // A slash before one of the folders that hold a user's or the system's files or removable media, and another
    // slash
    if (t.kind == EscKind::Char && s[k] == '/')
    {
        static constexpr std::string_view kFolders[] = {"Users/", "home/",    "tmp/",   "var/",       "mnt/",
                                                        "opt/",   "private/", "media/", "run/media/", "Volumes/"};
        for (const std::string_view folder : kFolders)
        {
            if (s.substr(k + 1, folder.size()) == folder)
                return k + 1 + folder.size();
        }
    }
    return 0;
}

// Appends the line with each directory path reduced to the text after its last separator. Only whole tokens are
// copied, so every escape of the line stays intact.
void append_scrubbed_line(std::string_view s, std::string &out)
{
    const size_t n = s.size();
    size_t i = 0;
    while (i < n)
    {
        // i is the line's start or the character that ended the last path, which starts no root, so the scan needs no
        // token before i
        size_t p = i;
        size_t prev = std::string_view::npos;
        size_t root_end = 0;
        while (p < n && (root_end = path_root_end(s, p, prev)) == 0)
        {
            prev = p;
            p += esc_token_at(s, p).len;
        }
        if (root_end == 0)
        {
            out.append(s.substr(i));
            return;
        }
        // A backslash right before the root goes with the path, so no escape is split
        const bool after_backslash = prev != std::string_view::npos && esc_token_at(s, prev).kind == EscKind::Backslash;
        const size_t start = after_backslash ? prev : p;
        out.append(s.substr(i, start - i));
        size_t keep = root_end;
        size_t j = root_end;
        while (j < n)
        {
            const EscToken t = esc_token_at(s, j);
            const char c = s[j];
            if (t.kind == EscKind::Break || t.kind == EscKind::Quote)
                break;
            if (t.kind == EscKind::Char && (c == '"' || c == ';' || static_cast<unsigned char>(c) < 0x20))
                break;
            if (t.kind == EscKind::Backslash || c == '/')
            {
                j += t.len;
                keep = j;
                continue;
            }
            // A space before another root ends this path, so each path of a value is reduced on its own
            if (c == ' ' && path_root_end(s, j + 1, j) != 0)
                break;
            j += t.len;
        }
        out.append(s.substr(keep, j - keep));
        i = j;
    }
}

// The setting a line names: the text before its first '=', without the spaces around it.
std::string_view settings_key(std::string_view line)
{
    const std::string_view key = line.substr(0, line.find('='));
    const size_t first = key.find_first_not_of(" \t\r");
    if (first == std::string_view::npos)
        return {};
    return key.substr(first, key.find_last_not_of(" \t\r") - first + 1);
}

// The text after a line's first '=', without the spaces around it; empty when the line has no '='.
std::string_view settings_value(std::string_view line)
{
    const size_t eq = line.find('=');
    if (eq == std::string_view::npos)
        return {};
    const std::string_view value = line.substr(eq + 1);
    const size_t first = value.find_first_not_of(" \t\r");
    if (first == std::string_view::npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
}

// Every print host setting, print_host_webui included: a host's URL can carry a user name and a password.
bool is_print_host_key(std::string_view key)
{
    return key.starts_with("print_host") || key.starts_with("printhost_");
}

// What the settings text keeps of a line.
enum class LineRule : uint8_t
{
    Keep,
    Drop,
    // The line is replaced by kRemovedPostProcess
    Removed,
};

constexpr std::string_view kRemovedPostProcess = "post_process = removed";

// The settings text keeps what a reproduction can use. A print host setting can contain a password, the notes are
// only stored and the post-processing scripts are handed to another program, so none of their text is kept. A
// post_process line with a value still shows that one was set.
LineRule line_rule(std::string_view line)
{
    const std::string_view key = settings_key(line);
    if (is_print_host_key(key) || key == "notes" || key == "filament_notes" || key == "printer_notes")
        return LineRule::Drop;
    if (key == "post_process")
    {
        // An empty list is written as nothing, a list of one empty item as ""
        const std::string_view value = settings_value(line);
        if (!value.empty() && value != "\"\"")
            return LineRule::Removed;
    }
    return LineRule::Keep;
}

} // namespace

std::string scrub_settings(std::string_view ini_text)
{
    std::string out;
    out.reserve(ini_text.size());
    std::string line;
    size_t pos = 0;
    while (pos < ini_text.size())
    {
        const size_t nl = ini_text.find('\n', pos);
        const size_t end = nl == std::string_view::npos ? ini_text.size() : nl;
        const std::string_view raw = ini_text.substr(pos, end - pos);
        pos = end + 1;
        LineRule rule = line_rule(raw);
        line.clear();
        if (rule == LineRule::Keep)
        {
            append_scrubbed_line(raw, line);
            // Checked again on the scrubbed line, whose head a reduced path can turn into one of those keys
            rule = line_rule(line);
        }
        if (rule == LineRule::Drop)
            continue;
        if (rule == LineRule::Removed)
            line = kRemovedPostProcess;
        out += line;
        if (nl != std::string_view::npos)
            out += '\n';
    }
    return out;
}

void publish_settings(std::string_view ini_text, int64_t slice_time)
{
    if (!g_enabled.load(std::memory_order_relaxed))
        return;
    // Scrubbed here, on the healthy slicing thread, where allocating the copy is fine; the crash path only copies
    // the buffer.
    const std::string scrubbed = scrub_settings(ini_text);
    const uint32_t idx = g_settings_writes.fetch_add(1, std::memory_order_relaxed) & 1u;
    SettingsBuf &b = g_settings[idx];
    b.seq.fetch_add(1, std::memory_order_release); // -> odd
    std::atomic_thread_fence(std::memory_order_release);
    const bool fits = scrubbed.size() <= kSettingsCap;
    if (!fits)
    {
        g_settings_overflow.store(true, std::memory_order_relaxed);
        bump(g_c_settings_overflow);
        b.len.store(0, std::memory_order_release);
    }
    else
    {
        std::memcpy(b.data, scrubbed.data(), scrubbed.size());
        b.len.store((uint32_t) scrubbed.size(), std::memory_order_release);
        b.slice.store(slice_time, std::memory_order_release);
    }
    b.seq.fetch_add(1, std::memory_order_release); // -> even
    if (fits)
    {
        g_settings_overflow.store(false, std::memory_order_relaxed); // a slice that fits clears the sticky flag
        g_settings_active.store(idx, std::memory_order_release);
    }
    else
        g_settings_active.store(UINT32_MAX, std::memory_order_release); // no stale previous .ini for this slice
}

void set_phase_running()
{
    g_phase.store("running", std::memory_order_release);
    // The start-up's modules (the toolkit, the OpenGL driver) are loaded by now
    if (g_installed.load(std::memory_order_acquire) && g_enabled.load(std::memory_order_acquire))
        refresh_module_table();
    // The start's thread settings are applied by now, so the main thread's TBB arena can be observed, and a worker of a
    // parallel loop the main thread runs before the first slice is registered as well
    if (g_enabled.load(std::memory_order_acquire))
        register_main_thread_pool();
}

bool tainted()
{
    return g_tainted.load(std::memory_order_acquire);
}

bool report_written()
{
    return g_report_done.load(std::memory_order_acquire);
}

void set_recovery_available(bool available)
{
    g_recovery_available.store(available, std::memory_order_release);
}

bool take_recovery(RecoveryInfo &out)
{
    // The taint is set before the capture, so wait for the finished report rather than hand out a partial one;
    // the one-shot is not consumed meanwhile.
    if (!g_tainted.load(std::memory_order_acquire) || !g_report_done.load(std::memory_order_acquire))
        return false;
    if (g_recovery_taken.exchange(true, std::memory_order_acq_rel))
        return false;
    // Off the crash path (the UI thread): the strings are built from the capture's fixed buffer here.
    out.crash_id = g_capture.crash_id;
    out.crash_base = crash_file_base(out.crash_id);
    out.pending_path = g_pending_path;
    out.report_text.assign(g_report, g_report_len.load(std::memory_order_acquire));
    out.fault_tid = g_capture.fault_tid;
    out.exception_pointers = exception_pointers_address();
    out.signature = g_capture.signature;
    out.pid = g_pid;
    out.start_time = g_own_start;
    if (g_capture.settings_complete && g_settings_written_ptr != nullptr)
    {
        out.settings_text.assign(g_settings_written_ptr, g_settings_written_len);
        out.settings_slice_time = g_capture.settings_slice_time;
    }
    return true;
}

void mark_copied()
{
    set_pending_state(g_pending_handle, detail::kStateCopied);
}

bool recovery_requested()
{
    return g_recovery_requested.load(std::memory_order_acquire);
}

void recovery_heartbeat()
{
    // The UI calls this while it defers the recovery (waiting for the top-level loop): each call moves the
    // parked owner's 60 s watchdog forward from now, bounded by the 180 s absolute cap it set at the park.
    // Once the recovery has started, the deadline is flat and a heartbeat no longer moves it.
    g_watchdog_extend.store(os::monotonic_tick(), std::memory_order_release);
}

void recovery_started()
{
    // The deadline and the heartbeat base first, then the flag: a loser that sees the flag reads a valid deadline.
    const int64_t now = os::monotonic_tick();
    g_park_cap.store(now + kRecoveryCapSeconds * g_qpc_freq, std::memory_order_release);
    g_watchdog_extend.store(now, std::memory_order_release);
    g_in_recovery.store(true, std::memory_order_release);
}

void set_phase_shutdown()
{
    g_phase.store("shutdown", std::memory_order_release);
}

bool dump_helper_running()
{
    return g_dump_helper_running.load(std::memory_order_acquire);
}

void flush_guard_report()
{
    // Without install() there is no crash folder to write into
    if (!g_installed.load(std::memory_order_acquire) || !g_enabled.load(std::memory_order_acquire) ||
        !g_guard_report_pending.load(std::memory_order_acquire))
        return;
    // The owner is held while the report is copied out and the pending file is cut back, so no real fault
    // writes into either meanwhile; a real fault that owns them already keeps both as they are. A real fault
    // meanwhile waits at most 2 s for the owner, then takes it.
    const uint32_t tid = os::current_tid();
    uint32_t expected = 0;
    if (!g_owner.compare_exchange_strong(expected, tid, std::memory_order_acq_rel))
    {
        bump(g_c_guard_flush_skipped);
        return;
    }
    g_guard_owner_tid.store(tid, std::memory_order_release);
    std::string report;
    std::string crash_id;
    if (g_guard_report_pending.exchange(false, std::memory_order_acq_rel) && !g_tainted.load(std::memory_order_acquire))
    {
        // The copy allocates, and a caught bad_alloc comes through here: a copy that fails loses the report,
        // counted, and the owner is released and the pending file cut back all the same
        try
        {
            report.assign(g_report, g_report_len.load(std::memory_order_acquire));
            crash_id = g_capture.crash_id; // read while the owner is held, with the report it names
        }
        catch (...)
        {
            report.clear();
            bump(g_c_guard_write_failed);
        }
        detail::reset_pending_to_header(g_pending_handle);
    }
    release_guard_owner(tid);
    if (report.empty())
        return;
    // crash-<ID>-guard.txt: each guard capture has its own ID, so a later real crash keeps its own name.
    g_guard_reports.fetch_add(1, std::memory_order_relaxed);
    try
    {
        const std::string base = crash_file_base(crash_id, /*guard*/ true);
        if (detail::write_crash_text(base, ".txt", report).empty())
            bump(g_c_guard_write_failed);
        else
            bump(g_c_guard_reports);
    }
    catch (...)
    {
        bump(g_c_guard_write_failed);
    }
}

// Kept out of line where link-time optimization could inline it into its catch site: the capture of a caught
// exception drops a fixed count of leading frames.
#if !defined(_MSC_VER)
__attribute__((noinline))
#endif
bool report_cpp_exception_and_end(const char *type, const char *what) noexcept
{
    // The report has nowhere to go without install() and its pending file: the caller's own handling runs
    if (!g_installed.load(std::memory_order_acquire) || !g_enabled.load(std::memory_order_acquire) ||
        g_pending_handle == os::invalid_file())
        return false;
    capture_caught(/*is_guard*/ false, type, what);
    // Reached only when handle_fault declined (a debugger, a re-entry): nothing was written
    return false;
}

// Kept out of line for the same reason as report_cpp_exception_and_end.
#if !defined(_MSC_VER)
__attribute__((noinline))
#endif
void report_cpp_exception_guarded(const char *type, const char *what) noexcept
{
    // Without install() there is no crash folder to write into
    if (!g_installed.load(std::memory_order_acquire) || !g_enabled.load(std::memory_order_acquire))
        return;
    // A capture lost to another fault's owner is counted as a loser (CRASH_LOSERS) and writes nothing
    if (capture_caught(/*is_guard*/ true, type, what))
        bump(g_c_cpp_exception_guard);
    flush_guard_report();
}

#if defined(PREFLIGHT_TEST_HOOKS)
void arm_static_destructor_test_point()
{
    // Made after every static object that exists before main, so it is among the first to be destroyed
    struct StaticDestructorTestPoint
    {
        ~StaticDestructorTestPoint() { crash_test_point("static_dtor"); }
    };
    static StaticDestructorTestPoint point;
    (void) point;
}
#endif

} // namespace Luminary::crash
