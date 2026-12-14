///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// The crash report's core types, the same on every platform: the seqlock rings, the per-thread activity slot, the
// allocation-free text appender, the captured-state record the formatter turns into text, the record a platform
// backend fills for the capture, the module lookups, the signature, the crash ID and the formatter. Standard C++
// only. Not included by any shared call site; only the crash report's own translation units and its unit tests
// include it.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_WIN32)
#include <excpt.h> // EXCEPTION_EXECUTE_HANDLER for the Windows CRASH_STAGE
#elif defined(__linux__) || defined(__APPLE__)
#include <setjmp.h> // sigsetjmp and sigjmp_buf for the POSIX CRASH_STAGE
#endif

#include "CrashReport.hpp"

namespace Luminary::crash::detail
{

// Caps. The report stays under 8 KB with these and the per-section budgets in the formatter.
constexpr size_t kUserRing = 32;      // user-action ring entries
constexpr size_t kPipelineRing = 128; // pipeline ring entries
constexpr size_t kScopeNest = 4;      // nested scopes kept per thread, innermost first (power of two)
static_assert((kScopeNest & (kScopeNest - 1)) == 0, "kScopeNest must be a power of two");
constexpr size_t kThreadNameLen = 32;      // bytes copied for a thread name
constexpr size_t kWhatMax = 64;            // bytes printed from a `what` literal
constexpr size_t kCppWhatLen = 160;        // bytes kept of a caught exception's what() text, its terminator included
constexpr size_t kMaxFrames = 48;          // stack frames walked
constexpr size_t kMaxModules = 48;         // distinct modules named (stack modules plus our own)
constexpr size_t kMaxThreads = 48;         // thread rows in the report
constexpr size_t kReportCap = 16 * 1024;   // report buffer; the target is under 8 KB, this leaves room
constexpr size_t kSettingsCap = 96 * 1024; // one full config, with headroom over the 20 to 60 KB seen
#if defined(__APPLE__)
// A GUI process on macOS loads over a thousand images from the shared cache (1040 measured), and the frameworks
// whose frames every stack carries (AppKit, HIToolbox, dyld) come late in load order
constexpr size_t kModuleTableCap = 2048; // modules one buffer of the module table holds, the first by load order
#else
constexpr size_t kModuleTableCap = 512; // modules one buffer of the module table holds, the first by load order
#endif

// --- seqlock ring ----------------------------------------------------------------------------------

// A fixed ring whose writers never block and whose reader skips an entry that is being written (torn)
// or that a later writer has lapped over. N must be a power of two. The sequence of a slot encodes
// the global write position in its high bits and an in-progress bit in bit 0.
template<class Entry, size_t N>
class SeqRing
{
    static_assert((N & (N - 1)) == 0, "N must be a power of two");

public:
    // Append one entry. Lock-free: claim the next position, mark the slot in progress, write the
    // fields, then publish the completed position.
    void push(const Entry &e) noexcept
    {
        const uint64_t p = m_next.fetch_add(1, std::memory_order_relaxed);
        Cell &c = m_cells[p & (N - 1)];
        c.seq.store((p << 1) | 1u, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);
        c.data = e;
        c.seq.store(p << 1, std::memory_order_release);
    }

    uint64_t write_pos() const noexcept { return m_next.load(std::memory_order_acquire); }

    // Read up to `count` entries ending at (but not including) `end_pos`, newest first, into `out`.
    // Each entry whose slot is in progress, changes under the read, or has been lapped (its slot now
    // holds a different position) is skipped and counted in `torn`. Returns the number written.
    size_t read_window(uint64_t end_pos, size_t count, Entry *out, size_t out_cap, uint64_t &torn) const noexcept
    {
        size_t n = 0;
        if (count > N)
            count = N;
        for (size_t k = 0; k < count && n < out_cap; ++k)
        {
            if (end_pos == 0)
                break;
            const uint64_t p = end_pos - 1 - k;
            if (p + 1 == 0 || k >= end_pos) // underflow guard: fewer than `count` entries exist
                break;
            const Cell &c = m_cells[p & (N - 1)];
            const uint64_t s1 = c.seq.load(std::memory_order_acquire);
            if (s1 & 1u) // in progress
            {
                ++torn;
                continue;
            }
            Entry tmp = c.data;
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t s2 = c.seq.load(std::memory_order_acquire);
            if (s1 != s2 || (s1 >> 1) != p) // torn under the read, or lapped by a newer writer
            {
                ++torn;
                continue;
            }
            out[n++] = tmp;
        }
        return n;
    }

    // Test aid: force a slot's sequence (to simulate an in-progress or lapped writer).
    void poke_seq_for_test(uint64_t pos, uint64_t seq) noexcept { m_cells[pos & (N - 1)].seq.store(seq); }

private:
    struct Cell
    {
        std::atomic<uint64_t> seq{0};
        Entry data{};
    };
    Cell m_cells[N];
    std::atomic<uint64_t> m_next{0};
};

struct ActionEntry
{
    int64_t tick = 0;
    int64_t a = 0;
    uint16_t action = 0;
};

struct PipelineEntry
{
    int64_t tick = 0;
    int64_t a = 0;
    const char *what = nullptr;
    uint64_t object_id = 0;
    int32_t bed = 0;
};

// One nested activity record.
struct ScopeEntry
{
    const char *what = nullptr;
    uint64_t object_id = 0;
    int32_t bed = 0;
};

// One thread's activity slot. alignas(64) so two workers' slots never share a cache line. The hot
// path (push/pop/name read) touches only this slot. A seqlock protects a read while the owner runs.
struct alignas(64) ScopeSlot
{
    std::atomic<uint32_t> owner_tid{0};
    std::atomic<uint32_t> depth{0}; // total nesting depth, may exceed kScopeNest
    std::atomic<uint64_t> seq{0};   // even = stable, odd = being written
    ScopeEntry entries[kScopeNest]{};
    char name[kThreadNameLen]{};

    // Ring of kScopeNest entries keyed by depth, so when nesting passes kScopeNest the innermost
    // entries are the ones kept (the deepest overwrite the shallowest). The sequence goes odd before
    // depth or the entry changes, so a reader that sees the new depth also sees an odd sequence (torn).
    void push(const char *what, int bed, uint64_t object_id) noexcept
    {
        seq.fetch_add(1, std::memory_order_release); // -> odd
        std::atomic_thread_fence(std::memory_order_release);
        const uint32_t d = depth.load(std::memory_order_relaxed);
        entries[d & (kScopeNest - 1)] = ScopeEntry{what, object_id, bed};
        depth.store(d + 1, std::memory_order_relaxed);
        seq.fetch_add(1, std::memory_order_release); // -> even
    }

    void pop() noexcept
    {
        uint32_t d = depth.load(std::memory_order_relaxed);
        if (d > 0)
            depth.store(d - 1, std::memory_order_relaxed);
    }

    void set_name(const char *n) noexcept
    {
        if (!n)
            return;
        size_t i = 0;
        for (; i + 1 < kThreadNameLen && n[i]; ++i)
            name[i] = n[i];
        name[i] = '\0';
    }

    // Snapshot the innermost entries (up to kScopeNest), newest first, under the seqlock. Returns the
    // count written and the total depth. Skips a torn read (returns 0, torn true).
    uint32_t snapshot(ScopeEntry *out, uint32_t &total_depth, bool &torn) const noexcept
    {
        const uint64_t s1 = seq.load(std::memory_order_acquire);
        total_depth = depth.load(std::memory_order_acquire);
        uint32_t kept = total_depth < kScopeNest ? total_depth : (uint32_t) kScopeNest;
        for (uint32_t k = 0; k < kept; ++k)
            out[k] = entries[(total_depth - 1 - k) & (kScopeNest - 1)]; // innermost first
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t s2 = seq.load(std::memory_order_acquire);
        torn = (s1 & 1u) || s1 != s2;
        return torn ? 0 : kept;
    }
};

// --- allocation-free appender ----------------------------------------------------------------------

// Appends text to a fixed buffer. No allocation, no printf. Overflow is flagged and further writes are
// dropped (the buffer stays null-terminated).
class Appender
{
public:
    Appender(char *buf, size_t cap) noexcept : m_buf(buf), m_cap(cap)
    {
        if (m_cap)
            m_buf[0] = '\0';
    }
    size_t len() const noexcept { return m_len; }
    bool overflow() const noexcept { return m_overflow; }

    Appender &ch(char c) noexcept
    {
        if (m_len + 1 < m_cap)
        {
            m_buf[m_len++] = c;
            m_buf[m_len] = '\0';
        }
        else
            m_overflow = true;
        return *this;
    }
    Appender &strn(const char *s, size_t n) noexcept
    {
        for (size_t i = 0; i < n && s[i]; ++i)
            ch(s[i]);
        return *this;
    }
    Appender &str(const char *s) noexcept { return s ? strn(s, SIZE_MAX) : *this; }
    Appender &u(uint64_t v) noexcept
    {
        char t[20];
        int i = 0;
        do
        {
            t[i++] = char('0' + v % 10);
            v /= 10;
        } while (v);
        while (i)
            ch(t[--i]);
        return *this;
    }
    Appender &i(int64_t v) noexcept
    {
        if (v < 0)
        {
            ch('-');
            return u(uint64_t(~uint64_t(v) + 1));
        }
        return u(uint64_t(v));
    }
    Appender &hex(uint64_t v, int width = 0) noexcept
    {
        char t[16];
        int n = 0;
        do
        {
            t[n++] = "0123456789abcdef"[v & 0xF];
            v >>= 4;
        } while (v);
        for (int w = n; w < width; ++w)
            ch('0');
        while (n)
            ch(t[--n]);
        return *this;
    }
    Appender &ptr(uint64_t v) noexcept
    {
        str("0x");
        return hex(v, 16);
    }

private:
    char *m_buf;
    size_t m_cap;
    size_t m_len = 0;
    bool m_overflow = false;
};

// --- module identity -------------------------------------------------------------------------------

// A loaded module: its extent and file name, and the identity the symbols are found by, which each backend fills in
// its own form: the PDB name, GUID and age of a Windows image, or the GNU build ID of an ELF object.
struct ModuleIdentity
{
    uint64_t base = 0;
    uint64_t size = 0;
    char file[64]{}; // image file name, no directory
    char pdb[64]{};  // PDB file name, no directory
    uint8_t guid[16]{};
    uint32_t age = 0;
    bool have_rsds = false;
    uint8_t build_id[20]{};   // the GNU build ID, its first build_id_len bytes
    uint8_t build_id_len = 0; // 0 when the module has none
};

// The index of the entry of `table` (`count` entries sorted by base) whose [base, base + size) holds `addr`, or -1.
int find_module(const ModuleIdentity *table, size_t count, uint64_t addr) noexcept;

// The file name part of a path: what follows its last '\' or '/'.
const char *basename_of(const char *p) noexcept;

// --- captured state --------------------------------------------------------------------------------

struct FrameRec
{
    uint64_t addr = 0;     // return address
    int module_index = -1; // into CaptureState::modules, or -1
    uint64_t offset = 0;   // addr - module base
};

struct ThreadRec
{
    uint32_t tid = 0;
    char name[kThreadNameLen]{};
    bool is_fault = false;
    bool torn = false;
    uint32_t total_depth = 0;
    uint32_t scope_count = 0;
    ScopeEntry scopes[kScopeNest]{};
};

enum class WalkStop : uint8_t
{
    Complete,
    RspDidNotGrow,
    OutOfBounds,
    NoFunctionEntry,
    LimitReached,
};

// Everything the formatter needs, collected from the live state stage by stage. A plain record of fixed
// arrays, so the formatter is a pure function of it and the test can build one by hand.
struct CaptureState
{
    // header
    uint32_t pid = 0;
    ProcessKind kind = ProcessKind::Gui;
    uint32_t hw_threads = 0;
    char version[32]{};
    char build_id[64]{};
    char config[16]{};    // RelWithDebInfo / Release
    char allocator[32]{}; // tbbmalloc / crt:...
    char phase[16]{};     // startup / running / shutdown
    bool drawing = false; // a frame of the 3D view was open, the fault on the UI thread or a foreign one
    // The fault was on a thread preFlight did not register, not the UI thread
    bool foreign_thread = false;
    char thread_name[kThreadNameLen]{};
    char os[96]{}; // the operating system and its packaging, printed when set

    // exception
    uint32_t code = 0;
    char code_name[48]{}; // the backend's name for the code; empty prints the NT status name, if any
    uint32_t fault_tid = 0;
    uint64_t fault_addr = 0;
    int fault_module = -1;
    uint64_t fault_offset = 0;
    bool has_access = false;
    uint64_t access_kind = 0; // 0 read, 1 write, 8 execute
    uint64_t access_target = 0;
    char cpp_type[96]{}; // decorated name for 0xE06D7363, else empty
    // A C++ exception a catch block handed over: its what() text (copy_exception_text), and `caught`, so the
    // report says its stack starts at the catch site
    char cpp_what[kCppWhatLen]{};
    bool caught = false;
    bool handled_by_guard = false;

    // sections
    FrameRec frames[kMaxFrames];
    size_t frame_count = 0;
    ModuleIdentity modules[kMaxModules];
    size_t module_count = 0;
    ThreadRec threads[kMaxThreads];
    size_t thread_count = 0;
    ActionEntry actions[kUserRing];
    size_t action_count = 0;
    PipelineEntry pipeline[kPipelineRing];
    size_t pipeline_count = 0;

    // own module, for `what` validation and the signature
    uint64_t own_base = 0;
    uint64_t own_size = 0;

    // settings
    bool settings_complete = false;
    bool settings_overflowed = false;
    int64_t settings_slice_time = 0;

    // counters (crash-path, static)
    uint64_t c_losers = 0;
    uint64_t c_torn = 0;
    uint64_t c_slots_full = 0;
    uint64_t c_filter_replaced = 0;
    uint64_t c_module_fallback = 0; // modules named through the loader's list, not the module table
    uint64_t c_module_unknown = 0;  // addresses in no module
    WalkStop walk_stop = WalkStop::Complete;
    char partial_stage[32]{};    // "" when no stage faulted
    uint32_t frames_skipped = 0; // leading handler and runtime frames dropped from a synthesized context

    // Ring entries are printed as milliseconds before the fault: QPC ticks at the capture and per second.
    int64_t fault_tick = 0;
    int64_t qpc_freq = 0;

    // The crash ID (XXXX-XXXX) and the UTC date and time of the fault: year, month, day, hour, minute,
    // second.
    char crash_id[10]{};
    uint16_t utc[6]{};
    bool have_utc = false;

    uint32_t signature = 0;
};

// What the capture needs from the platform about one fault, filled by the backend before it calls collect(), so
// the core never names the platform's fault record.
struct FaultSource
{
    uint32_t code = 0;               // the fault's code
    const char *code_name = nullptr; // its name, or null
    uint64_t fault_addr = 0;         // the address of the faulting instruction
    bool has_access = false;         // a memory access fault: its kind (0 read, 1 write, 8 execute) and target
    uint64_t access_kind = 0;
    uint64_t access_target = 0;
    char cpp_type[96]{};           // a thrown C++ type the backend decoded from the fault, or empty
    const void *context = nullptr; // the backend's register context, for the stack walk
    uint32_t tid = 0;              // the faulting thread
    int64_t tick = 0;              // the monotonic tick at the capture
    uint16_t utc[6]{};             // the UTC date and time of the capture: year, month, day, hour, minute, second
    bool have_utc = false;
};

// An address range [begin, end), used for our own handler functions.
struct AddrRange
{
    uint64_t begin = 0;
    uint64_t end = 0;
};

// A module named by its file name: the whole name when `exact`, else its start. Compared without case, so it is
// written in lower case.
struct ModuleName
{
    const char *name;
    bool exact;
};

#if defined(_WIN32)
// The allocator's modules and the heap's: a fault in one leaves the heap damaged, so recovery is not attempted.
inline constexpr const char *kAllocatorModules[] = {"tbbmalloc.dll", "tbbmalloc_proxy.dll", "ntdll.dll"};
// The runtime's modules, whose frames lead a stack captured inside our own handler.
inline constexpr ModuleName kRuntimeModules[] = {
    {"ucrtbase", false}, {"vcruntime", false}, {"msvcp", false}, {"ntdll.dll", true}, {"kernelbase.dll", true}};
#elif defined(__APPLE__)
// The allocator, the memory routines a bad pointer is handed to (memcpy, memset, strlen) and the loader: a fault in
// one may leave the heap damaged, so recovery is not attempted.
inline constexpr const char *kAllocatorModules[] = {"libsystem_malloc.dylib", "libsystem_platform.dylib", "dyld"};
// The runtime's modules, whose frames lead a stack captured inside our own handler: the kernel calls, the threads, the
// signal trampoline, the C library, the C++ runtime, dispatch, the Objective-C runtime and the loader. Written in
// lower case like every entry, so libobjc.A.dylib is libobjc.a.dylib here.
inline constexpr ModuleName kRuntimeModules[] = {
    {"libsystem_kernel.dylib", true}, {"libsystem_pthread.dylib", true}, {"libsystem_platform.dylib", true},
    {"libsystem_c.dylib", true},      {"libc++abi.dylib", true},         {"libc++.1.dylib", true},
    {"libdispatch.dylib", true},      {"libobjc.a.dylib", true},         {"dyld", true}};
#else
// The allocator's modules and the heap's: a fault in one leaves the heap damaged, so recovery is not attempted.
inline constexpr const char *kAllocatorModules[] = {"libc.so.6", "ld-linux-x86-64.so.2", "ld-linux-aarch64.so.1"};
// The runtime's modules, whose frames lead a stack captured inside our own handler.
inline constexpr ModuleName kRuntimeModules[] = {{"libc.so.6", true},
                                                 {"libgcc_s.so.1", true},
                                                 {"libstdc++.so.6", true},
                                                 {"ld-linux-x86-64.so.2", true},
                                                 {"ld-linux-aarch64.so.1", true},
                                                 {"linux-vdso.so.1", true}};
#endif

// For an event captured inside our own handler (abort, terminate, purecall, invalid parameter): counts
// the leading frames that belong to the runtime (a module of kRuntimeModules) or lie inside one of
// `handlers`. Returns 0 when every frame would be skipped, so the stack is never emptied.
size_t count_runtime_frames(const CaptureState &st, const AddrRange *handlers, size_t n_handlers) noexcept;
// Drops `n` leading frames, moves the fault to the first kept frame and records the count.
void drop_leading_frames(CaptureState &st, size_t n) noexcept;

// A `what` pointer is printed only when it lies inside our own module image.
inline bool what_in_module(const CaptureState &st, const char *what) noexcept
{
    const uint64_t p = reinterpret_cast<uint64_t>(what);
    return what && st.own_base && p >= st.own_base && p < st.own_base + st.own_size;
}

// Computes the 32-bit signature from the fault module+offset and the first three frames inside our own
// module. Same site, same build gives the same value; different sites differ.
uint32_t compute_signature(const CaptureState &st) noexcept;

// The crash ID, without allocation: `seed` (random, taken at install) mixed with the QPC tick, the PID
// and the faulting thread id, as 40 bits of Crockford base32 in `out`, "XXXX-XXXX" and a terminator.
// For one seed, PID and thread, ticks that differ (modulo 2^40) always give different IDs.
void make_crash_id(uint64_t seed, uint64_t tick, uint32_t pid, uint32_t tid, char out[10]) noexcept;

// The NT status name of `code` (the hardware faults and the report's own synthetic codes), or "" when it has none.
// The formatter prints it when the backend gave no name of its own.
const char *exception_name(uint32_t code) noexcept;

// The header line of a report whose fault came while a frame of the 3D view was open (CaptureState::drawing), printed
// after the process line; the next launch's collection of pending files looks for it as a whole line
inline constexpr char kDrawingLine[] = "drawing: a frame of the 3D view";
// The header line of a report whose fault came on a thread preFlight did not register and that is not the UI thread
// (CaptureState::foreign_thread), printed after the drawing line; read by the next launch like the drawing line
inline constexpr char kForeignThreadLine[] = "thread: not registered by preFlight";

// The pure formatter: CaptureState to text. Zero allocations, bounded by the per-section budgets, the
// whole report null-terminated. Returns the length written (may be < produced if the buffer filled).
size_t format_report(const CaptureState &st, char *out, size_t cap) noexcept;

// Copies an exception's what() text for the report, allocation-free: at most cap - 1 bytes and a terminator, a
// control character as a space, and each token that holds a path (a drive, UNC or absolute path, or any
// backslash) or names a model or G-code file replaced by "<path>"; a token opened by a quote runs to its closing
// quote. A truncation never splits a UTF-8 sequence or a replacement. Returns the length written.
size_t copy_exception_text(char *out, size_t cap, const char *src) noexcept;

} // namespace Luminary::crash::detail

// CRASH_STAGE(name, body) runs one stage of collect(). The body is the rest of the arguments, so a comma in it needs
// no parentheses. A fault inside the body ends that stage only: the stage calls set_partial(name), so the report
// reads "capture partial at <name>", and collect() goes on with the next stage. Each platform backend supplies the
// expansion; a stage that may hold a lock when it faults must not be left by a jump, and such a backend ends the
// process there instead. On Windows it is a __try whose __except handles every exception. On Linux and macOS the
// stage sets the calling thread's jump point, g_stage_jmp, which the backend's fault handler returns to with
// siglongjmp, and names itself in g_stage_name while its body runs (nullptr outside every stage), so the handler
// knows which stage a fault interrupted. The signal fences keep the compiler from moving either store across the body.
#if defined(_WIN32)
#define CRASH_STAGE(name, ...)           \
    __try                                \
    {                                    \
        __VA_ARGS__                      \
    }                                    \
    __except (EXCEPTION_EXECUTE_HANDLER) \
    {                                    \
        set_partial(name);               \
    }
#elif defined(__linux__) || defined(__APPLE__)
#define CRASH_STAGE(name, ...)                               \
    {                                                        \
        g_stage_name = (name);                               \
        std::atomic_signal_fence(std::memory_order_seq_cst); \
        if (sigsetjmp(g_stage_jmp, 1) == 0)                  \
        {                                                    \
            __VA_ARGS__                                      \
        }                                                    \
        else                                                 \
        {                                                    \
            set_partial(name);                               \
        }                                                    \
        std::atomic_signal_fence(std::memory_order_seq_cst); \
        g_stage_name = nullptr;                              \
    }
#endif
