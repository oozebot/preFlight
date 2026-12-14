///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's Linux entry: install, the signal handler that hands a fault to the core's collect(), the
// single-owner protocol between faulting threads, the park that waits for the GUI's recovery, each registered
// thread's alternate signal stack and the end of the process. The handler runs on the alternate stack and touches
// only static memory prepared at install: it takes no lock, allocates nothing, uses no stdio, throws nothing and makes
// only async-signal-safe calls, backtrace() among them once install has warmed it. A fault inside a capture stage
// re-enters the handler, which returns to the stage's jump point, or ends the process with the report written so far
// when the fault lies outside preFlight's own code, where a lock may be held.

#if defined(__linux__)

#include "CrashInternalLinux.hpp"
#include "CrashState.hpp"
#include "CrashFilesInternal.hpp"
#include "CrashReport.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <thread>

namespace Luminary::crash
{

namespace detail
{

// A program counter the stack walk could not read, so the stack is frame #0 alone; registered at install.
std::atomic<uint64_t> *g_c_pc_unreadable = nullptr;

bool is_stack_overflow(uint64_t addr, uint64_t stack_low, uint64_t gap) noexcept
{
    return stack_low != 0 && addr < stack_low && stack_low - addr <= gap;
}

unsigned end_status(int sig, uint32_t code) noexcept
{
    return sig != 0 ? 128u + unsigned(sig) : (code & 0xFFu);
}

} // namespace detail

using namespace detail;

namespace
{

// The signals the handler captures. SIGSYS names the syscall a seccomp filter trapped.
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP, SIGSYS};

// The alternate signal stack each registered thread gets, so the handler has room after a stack overflow; one
// inaccessible page is mapped below it. Safe range 64 KB to 1 MB.
constexpr size_t kAltStackBytes = 64 * 1024;

// os::monotonic_tick() counts nanoseconds.
constexpr int64_t kTicksPerSecond = 1000000000;

constexpr uint32_t kCodeCppException = 0xE06D7363; // the report's code for a caught C++ exception

// An access the fault does not tell apart, printed as "access of".
constexpr uint64_t kAccessUnknown = 2;

struct sigaction g_action;  // the handler's registration, applied again by reassert_filter() and on each SIGABRT
sigset_t g_unblock;         // the hardware signals the handler unblocks first
bool g_stderr_pipe = false; // the console's stderr is a pipe or a socket
size_t g_page = 4096;
uint64_t g_initial_stack_gap = 0; // the kernel's gap below the initial thread's stack, in bytes
char g_libc_version[32];          // "glibc 2.39", or "glibc unknown"
char g_os_line[sizeof(CaptureState::os)];
char g_code_name[sizeof(CaptureState::code_name)]; // written by the owner only
// The exit status once the owner's report is written; 0 while the owner is a guard capture, which does not end
std::atomic<unsigned> g_end_status{0};

std::atomic<uint64_t> *g_c_altstack_failed = nullptr;
std::atomic<uint64_t> *g_c_stack_bounds_failed = nullptr;
std::atomic<uint64_t> *g_c_handler_install_failed = nullptr;
std::atomic<uint64_t> *g_c_own_module_unknown = nullptr;

// The calling thread's alternate signal stack (its mapping, the guard page included), the low bound of its own stack
// and the gap below that bound that a stack overflow faults in.
struct ThreadStack
{
    void *map = nullptr;
    size_t map_size = 0;
    uint64_t low = 0;
    uint64_t guard = 0;
};
thread_local ThreadStack t_stack;

// Unmaps the alternate stack at thread exit, once the thread no longer uses it. The main thread keeps its stack until
// the process ends, so a fault in a static destructor, which runs after its thread_local destructors, has one.
struct ThreadStackReleaser
{
    ~ThreadStackReleaser()
    {
        if (!t_stack.map || os::current_tid() == g_main_tid)
            return;
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        if (::sigaltstack(&off, nullptr) == 0)
            ::munmap(t_stack.map, t_stack.map_size);
        t_stack = ThreadStack{};
    }
};
thread_local ThreadStackReleaser t_stack_releaser; // touched only when a stack is mapped

// Set while this thread runs collect(): a fault then is inside a capture stage.
thread_local std::atomic<bool> t_in_collect{false};

// The fault as the handler or a catch site hands it over.
struct RawFault
{
    int sig = 0; // the signal, or 0 for a caught C++ exception
    const siginfo_t *info = nullptr;
    const FaultContext *ctx = nullptr;
};

// --- small async-signal-safe helpers ---------------------------------------------------------------

// Up to cap - 1 bytes of `path` into `buf`, terminated; the count, or -1. Only open, read and close.
long read_small_file(const char *path, char *buf, size_t cap) noexcept
{
    if (cap == 0)
        return -1;
    buf[0] = '\0';
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t n = 0;
    while (n + 1 < cap)
    {
        const ssize_t r = ::read(fd, buf + n, cap - 1 - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        n += size_t(r);
    }
    ::close(fd);
    buf[n] = '\0';
    return long(n);
}

// The text after `key` on the line of `text` that starts with it, or null.
const char *find_line(const char *text, const char *key) noexcept
{
    const size_t n = std::strlen(key);
    for (const char *p = text; p && *p;)
    {
        if (std::strncmp(p, key, n) == 0)
            return p + n;
        p = std::strchr(p, '\n');
        if (p)
            ++p;
    }
    return nullptr;
}

// A debugger is attached: TracerPid in /proc/self/status is not 0.
bool debugger_attached() noexcept
{
    char status[2048];
    if (read_small_file("/proc/self/status", status, sizeof(status)) <= 0)
        return false;
    const char *p = find_line(status, "TracerPid:");
    if (!p)
        return false;
    while (*p == ' ' || *p == '\t')
        ++p;
    return *p >= '1' && *p <= '9';
}

uint64_t context_pc(const ucontext_t *uc) noexcept
{
    if (!uc)
        return 0;
#if defined(__x86_64__)
    return uint64_t(uc->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
    return uint64_t(uc->uc_mcontext.pc);
#else
    return 0;
#endif
}

// Read (0), write (1) or execute (8), from the page fault's error code; unknown when the registers do not say.
uint64_t access_kind_of(const ucontext_t *uc) noexcept
{
#if defined(__x86_64__)
    // Trap 14 is the page fault: its error code sets bit 1 for a write and bit 4 for an instruction fetch
    if (uc && uc->uc_mcontext.gregs[REG_TRAPNO] == 14)
    {
        const uint64_t err = uint64_t(uc->uc_mcontext.gregs[REG_ERR]);
        if (err & 0x10)
            return 8;
        return (err & 0x2) ? 1 : 0;
    }
#else
    (void) uc;
#endif
    return kAccessUnknown;
}

// An si_code whose si_addr is the address the access faulted at.
bool page_fault_code(int sig, int code) noexcept
{
    if (sig == SIGSEGV)
    {
        if (code == SEGV_MAPERR || code == SEGV_ACCERR)
            return true;
#if defined(SEGV_PKUERR)
        if (code == SEGV_PKUERR)
            return true;
#endif
        return false;
    }
    return sig == SIGBUS && code > 0 && code != SI_KERNEL;
}

const char *signal_name(int sig) noexcept
{
    switch (sig)
    {
    case SIGSEGV:
        return "SIGSEGV";
    case SIGBUS:
        return "SIGBUS";
    case SIGFPE:
        return "SIGFPE";
    case SIGILL:
        return "SIGILL";
    case SIGABRT:
        return "SIGABRT";
    case SIGTRAP:
        return "SIGTRAP";
    case SIGSYS:
        return "SIGSYS";
    default:
        return "signal";
    }
}

#define CRASH_SI_CODE(c) \
    case c:              \
        return #c;

// The si_code's name: the sender's (SI_USER, SI_TKILL, SI_KERNEL, ...) or the signal's own; null when it has none.
const char *si_code_name(int sig, int code) noexcept
{
    switch (code)
    {
        CRASH_SI_CODE(SI_USER)
        CRASH_SI_CODE(SI_KERNEL)
        CRASH_SI_CODE(SI_QUEUE)
        CRASH_SI_CODE(SI_TIMER)
        CRASH_SI_CODE(SI_MESGQ)
        CRASH_SI_CODE(SI_ASYNCIO)
        CRASH_SI_CODE(SI_SIGIO)
        CRASH_SI_CODE(SI_TKILL)
#if defined(SI_DETHREAD)
        CRASH_SI_CODE(SI_DETHREAD)
#endif
#if defined(SI_ASYNCNL)
        CRASH_SI_CODE(SI_ASYNCNL)
#endif
    default:
        break;
    }
    if (sig == SIGSEGV)
    {
        switch (code)
        {
            CRASH_SI_CODE(SEGV_MAPERR)
            CRASH_SI_CODE(SEGV_ACCERR)
#if defined(SEGV_BNDERR)
            CRASH_SI_CODE(SEGV_BNDERR)
#endif
#if defined(SEGV_PKUERR)
            CRASH_SI_CODE(SEGV_PKUERR)
#endif
#if defined(SEGV_MTEAERR)
            CRASH_SI_CODE(SEGV_MTEAERR)
#endif
#if defined(SEGV_MTESERR)
            CRASH_SI_CODE(SEGV_MTESERR)
#endif
#if defined(SEGV_CPERR)
            CRASH_SI_CODE(SEGV_CPERR)
#endif
        default:
            break;
        }
    }
    if (sig == SIGBUS)
    {
        switch (code)
        {
            CRASH_SI_CODE(BUS_ADRALN)
            CRASH_SI_CODE(BUS_ADRERR)
            CRASH_SI_CODE(BUS_OBJERR)
#if defined(BUS_MCEERR_AR)
            CRASH_SI_CODE(BUS_MCEERR_AR)
#endif
#if defined(BUS_MCEERR_AO)
            CRASH_SI_CODE(BUS_MCEERR_AO)
#endif
        default:
            break;
        }
    }
    if (sig == SIGFPE)
    {
        switch (code)
        {
            CRASH_SI_CODE(FPE_INTDIV)
            CRASH_SI_CODE(FPE_INTOVF)
            CRASH_SI_CODE(FPE_FLTDIV)
            CRASH_SI_CODE(FPE_FLTOVF)
            CRASH_SI_CODE(FPE_FLTUND)
            CRASH_SI_CODE(FPE_FLTRES)
            CRASH_SI_CODE(FPE_FLTINV)
            CRASH_SI_CODE(FPE_FLTSUB)
#if defined(FPE_FLTUNK)
            CRASH_SI_CODE(FPE_FLTUNK)
#endif
#if defined(FPE_CONDTRAP)
            CRASH_SI_CODE(FPE_CONDTRAP)
#endif
        default:
            break;
        }
    }
    if (sig == SIGILL)
    {
        switch (code)
        {
            CRASH_SI_CODE(ILL_ILLOPC)
            CRASH_SI_CODE(ILL_ILLOPN)
            CRASH_SI_CODE(ILL_ILLADR)
            CRASH_SI_CODE(ILL_ILLTRP)
            CRASH_SI_CODE(ILL_PRVOPC)
            CRASH_SI_CODE(ILL_PRVREG)
            CRASH_SI_CODE(ILL_COPROC)
            CRASH_SI_CODE(ILL_BADSTK)
#if defined(ILL_BADIADDR)
            CRASH_SI_CODE(ILL_BADIADDR)
#endif
        default:
            break;
        }
    }
    if (sig == SIGTRAP)
    {
        switch (code)
        {
            CRASH_SI_CODE(TRAP_BRKPT)
            CRASH_SI_CODE(TRAP_TRACE)
#if defined(TRAP_BRANCH)
            CRASH_SI_CODE(TRAP_BRANCH)
#endif
#if defined(TRAP_HWBKPT)
            CRASH_SI_CODE(TRAP_HWBKPT)
#endif
#if defined(TRAP_UNK)
            CRASH_SI_CODE(TRAP_UNK)
#endif
        default:
            break;
        }
    }
#if defined(SYS_SECCOMP)
    if (sig == SIGSYS)
    {
        switch (code)
        {
            CRASH_SI_CODE(SYS_SECCOMP)
#if defined(SYS_USER_DISPATCH)
            CRASH_SI_CODE(SYS_USER_DISPATCH)
#endif
        default:
            break;
        }
    }
#endif
    return nullptr;
}

#undef CRASH_SI_CODE

// The address lies in the gap below the calling thread's stack that an overflow faults in.
bool stack_overflow_at(uint64_t addr) noexcept
{
    return is_stack_overflow(addr, t_stack.low, t_stack.guard);
}

// The instruction that faulted is in the C library.
bool fault_in_c_library() noexcept
{
    const int m = g_capture.fault_module;
    if (m < 0 || size_t(m) >= g_capture.module_count)
        return false;
    const char *file = g_capture.modules[m].file;
    return std::strncmp(file, "libc.so", 7) == 0 || std::strncmp(file, "libc-", 5) == 0;
}

// Appends `suffix` to the terminated text in `buf` only when all of it fits.
void append_if_room(char *buf, size_t cap, const char *suffix) noexcept
{
    const size_t len = std::strlen(buf);
    const size_t add = std::strlen(suffix);
    if (len + add < cap)
        std::memcpy(buf + len, suffix, add + 1);
}

// --- the fault record ------------------------------------------------------------------------------

// The fault as collect() takes it: the code (the signal's number, or the C++ exception code), its name, the faulting
// instruction, the access and its target for a page fault, the context for the stack walk, and the thread, tick and
// UTC time of the capture. Runs on the owner only, which alone writes g_code_name.
void fill_fault_source(const RawFault &f, uint32_t tid, FaultSource &src) noexcept
{
    src.tid = tid;
    src.tick = os::monotonic_tick();
    timespec now{};
    if (::clock_gettime(CLOCK_REALTIME, &now) == 0)
    {
        os::utc_from_unix(int64_t(now.tv_sec), src.utc);
        src.have_utc = true;
    }
    src.context = f.ctx;
    if (f.sig == 0)
    {
        // A caught C++ exception: its first frame, the catch site, is also its address
        src.code = kCodeCppException;
        src.code_name = exception_name(kCodeCppException);
        src.fault_addr = f.ctx && f.ctx->frame_count > 0 ? f.ctx->frames[0] : 0;
        return;
    }
    const ucontext_t *uc = f.ctx ? f.ctx->uc : nullptr;
    const int code = f.info ? f.info->si_code : 0;
    const uint64_t addr = f.info ? uint64_t(uintptr_t(f.info->si_addr)) : 0;
    src.code = uint32_t(f.sig);
    src.fault_addr = context_pc(uc);
    // Only a page fault's si_addr is an access target: a non-canonical pointer arrives as SI_KERNEL with 0 there
    const bool page_fault = page_fault_code(f.sig, code);
    if (page_fault)
    {
        src.has_access = true;
        src.access_kind = access_kind_of(uc);
        src.access_target = addr;
    }
    Appender name(g_code_name, sizeof(g_code_name));
    name.str(signal_name(f.sig)).ch(' ').u(uint64_t(f.sig)).str(", ");
    if (const char *code_text = si_code_name(f.sig, code))
        name.str(code_text);
    else
        name.str("si_code ").i(code);
    if (f.sig == SIGSEGV && page_fault && stack_overflow_at(addr))
        name.str(", stack overflow");
#if defined(SYS_SECCOMP) && defined(si_syscall)
    if (f.sig == SIGSYS && code == SYS_SECCOMP && f.info)
        name.str(", syscall ").i(f.info->si_syscall);
#endif
    src.code_name = g_code_name;
}

// What only this backend knows, added to the capture collect() filled: the OS line, and the words that send the
// reader past the leading frames when the faulting instruction is in the C library.
void finish_capture() noexcept
{
    copy_str(g_capture.os, sizeof(g_capture.os), g_os_line);
    if (g_capture.code >= 1 && g_capture.code <= 64 && fault_in_c_library())
        append_if_room(g_capture.code_name, sizeof(g_capture.code_name), ", in the C library");
}

// The capture as text, into the pending file with the settings it holds. Returns the report's length.
size_t format_and_store_report() noexcept
{
    finish_capture();
    const size_t report_len = format_report(g_capture, g_report, kReportCap);
    g_report_len.store(report_len, std::memory_order_release);
    const bool settings = g_capture.settings_complete;
    write_report_to_pending(g_pending_handle, g_capture.crash_id, g_report, report_len,
                            settings ? g_settings_written_ptr : nullptr, settings ? g_settings_written_len : 0);
    return report_len;
}

// The console writes the report to stderr after the file. SIGPIPE is blocked first, so a reader that has gone fails
// the write instead of ending the process; a pipe or a socket is switched to non-blocking, so a full one whose reader
// has gone cannot hold the process; anything else is written until done, within a bounded number of calls.
void write_stderr(const char *text, size_t len) noexcept
{
    if (g_kind != ProcessKind::Console || len == 0)
        return;
    sigset_t pipe_signal;
    sigemptyset(&pipe_signal);
    sigaddset(&pipe_signal, SIGPIPE);
    ::pthread_sigmask(SIG_BLOCK, &pipe_signal, nullptr);
    if (g_stderr_pipe)
    {
        const int flags = ::fcntl(STDERR_FILENO, F_GETFL);
        if (flags >= 0)
            ::fcntl(STDERR_FILENO, F_SETFL, flags | O_NONBLOCK);
    }
    size_t off = 0;
    for (int calls = 0; off < len && calls < 64; ++calls)
    {
        const ssize_t n = ::write(STDERR_FILENO, text + off, len - off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        off += size_t(n);
    }
}

// Hands the signal to its default action. A fault the instruction raised is returned from, so the instruction runs
// again and faults under the default action, where a debugger stops with the frames intact; any other signal is
// raised again.
void pass_to_default(int sig, const siginfo_t *info) noexcept
{
    struct sigaction dfl;
    std::memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    ::sigaction(sig, &dfl, nullptr);
    const bool from_instruction = info && info->si_code > 0 &&
                                  (sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE || sig == SIGILL);
    if (!from_instruction)
        ::raise(sig);
}

// The signals that ask the process to end. SIGINT is not among them: the embedded Python takes it at its first use.
constexpr int kEndSignals[] = {SIGTERM, SIGHUP};

std::atomic<uint64_t> *g_c_end_signal_not_hooked = nullptr;

// A signal that asks the process to end. The session marker is marked first, unless a fault or a clean exit owns
// it, and only then is the signal handed to its default action, which ends the process with the status it has
// without this handler. Until then the handler stays registered, so a second signal of the same kind, on this
// thread or another, marks again instead of ending the process with the marker open.
void on_end_signal(int sig) noexcept
{
    const int saved_errno = errno;
    mark_ended_by_request();
    pass_to_default(sig, nullptr);
    // Reached only where the default action does not end the process: the first process of a process namespace
    errno = saved_errno;
}

// The status the process ends with: 128 plus the signal for a fault, the code's low byte for a caught exception.
unsigned end_status_of(const RawFault &f) noexcept
{
    return end_status(f.sig, kCodeCppException);
}

// --- the owner protocol ----------------------------------------------------------------------------

// The single-owner protocol and the write. Returns only when it declined (the off switch, a debugger, or a re-entry
// of a caught exception's capture) and on the guard path, once its report is in the pending file or another fault
// owns the crash; any other fault waits for the recovery and then ends the process, or ends it at once. `caught`
// names a C++ exception a catch block handed over.
void handle_fault(const RawFault &f, bool is_guard, bool force_terminate, CaughtException *caught) noexcept
{
    if (!g_enabled.load(std::memory_order_acquire))
        return;
    if (debugger_attached())
        return; // the debugger stops at the fault with the frames intact

    const unsigned status = end_status_of(f);
    const uint32_t tid = os::current_tid();
    uint32_t expected = 0;
    if (!g_owner.compare_exchange_strong(expected, tid, std::memory_order_acq_rel))
    {
        if (expected == tid)
            return; // re-entry during the capture
        // A loser, counted at once so the owner's report can name it. The guard returns.
        bump(g_c_losers);
        if (is_guard)
            return;
        // Every other loser waits at most 2 s. The guard's capture, or its report's flush, releases the owner without
        // ending the process: the loser then takes the owner and writes its own report, and takes it from a guard
        // that still holds it once the 2 s are up. A real fault's owner never releases it; it ends the process, so
        // its report being complete ends the wait early.
        bool owner = false;
        for (int i = 0; i < 20 && !owner && !g_report_done.load(std::memory_order_acquire); ++i)
        {
            os::sleep_ms(100);
            uint32_t released = 0;
            owner = g_owner.compare_exchange_strong(released, tid, std::memory_order_acq_rel);
        }
        if (!owner)
        {
            uint32_t guard = g_guard_owner_tid.load(std::memory_order_acquire);
            owner = guard != 0 && g_owner.compare_exchange_strong(guard, tid, std::memory_order_acq_rel);
        }
        if (!owner)
        {
            // A real fault owns the crash. The UI thread does not wait on it (it would block the recovery). Any other
            // loser waits for the owner to end the process, and ends it itself only once the owner's own watchdog has
            // run out and a margin more: the parked owner's current deadline (extended by the UI's heartbeats, capped
            // at 180 s, flat once the recovery has started), or 60 s from now while its capture still runs.
            if (tid != g_main_tid)
            {
                const int64_t margin = 5 * g_qpc_freq;
                const int64_t unparked = os::monotonic_tick() + 60 * g_qpc_freq;
                for (;;)
                {
                    os::sleep_ms(100);
                    const int64_t parked = park_deadline();
                    if (os::monotonic_tick() >= (parked != 0 ? parked : unparked) + margin)
                        break;
                }
            }
            terminate_now(status);
        }
        // The owner now: it writes the report, so it is not one of the losers
        if (g_c_losers)
            g_c_losers->fetch_sub(1, std::memory_order_relaxed);
        bump(g_c_owner_taken_from_guard);
    }

    // Winner. A guard report not yet flushed is cut out of the pending file first, so the file holds this report only;
    // the handled fault it described is counted as dropped.
    g_guard_owner_tid.store(is_guard ? tid : 0, std::memory_order_release);
    if (g_guard_report_pending.exchange(false, std::memory_order_acq_rel))
    {
        detail::reset_pending_to_header(g_pending_handle);
        bump(g_c_guard_dropped);
    }

    // Tainted before the capture, so every taint gate closes as soon as a real fault is being handled and the GUI's
    // "tainted, never requested" deadline also covers a capture that blocks. The guard never taints: it recovers, and
    // a taint would make the GUI restart.
    if (!is_guard)
        g_tainted.store(true, std::memory_order_release);
    g_end_status.store(is_guard ? 0u : status, std::memory_order_relaxed);

    FaultSource src;
    fill_fault_source(f, tid, src);
    t_in_collect.store(true, std::memory_order_relaxed);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    collect(src, is_guard, /*synthetic*/ false, caught);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    t_in_collect.store(false, std::memory_order_relaxed);

    const size_t report_len = format_and_store_report();
    if (is_guard)
    {
        // A deliberate recovery: it never waits or terminates. The owner is released so a later real fault can
        // capture, unless a loser has taken it over meanwhile; flush_guard_report() moves the report out of the
        // pending file once the guard has recovered.
        g_guard_report_pending.store(true, std::memory_order_release);
        release_guard_owner(tid);
        return;
    }

    write_stderr(g_report, report_len); // the console only; after the file
    g_report_done.store(true, std::memory_order_release);

    if (!force_terminate && should_wait_for_recovery(tid))
    {
        // Park: the UI thread copies the report, saves the recovery copy and restarts, then ends the process. The
        // watchdog that ends it if the UI never finishes has three phases:
        //   parked:     60 s from the park, if the UI never gets to the recovery;
        //   deferred:   each recovery heartbeat (while the UI defers for an open modal loop) moves it to 60 s from
        //               that heartbeat, to no more than 180 s from the fault;
        //   recovering: once recovery_started(), a flat kRecoveryCapSeconds from that call.
        const int64_t start = os::monotonic_tick();
        // The heartbeat base first, then the cap: a loser that sees the cap reads a valid deadline.
        g_watchdog_extend.store(start, std::memory_order_release);
        g_park_cap.store(start + 180 * g_qpc_freq, std::memory_order_release);
        g_recovery_requested.store(true, std::memory_order_release);
        while (os::monotonic_tick() < park_deadline())
            os::sleep_ms(100);
        terminate_now(status);
    }
    terminate_now(status);
}

// The ends-at-once signals: abort() and every SIGABRT, a trap instruction, a trapped syscall.
bool ends_at_once(int sig) noexcept
{
    return sig == SIGABRT || sig == SIGTRAP || sig == SIGSYS;
}

// The address lies in preFlight's own image.
bool in_own_module(uint64_t pc) noexcept
{
    return g_own_module.size != 0 && pc - g_own_module.base < g_own_module.size;
}

// A fault on the thread that owns the crash. Inside a capture stage (g_stage_name set) with the program counter in
// preFlight's own code it returns to the stage's jump point, so the report reads "capture partial at <stage>" and
// the capture goes on. Inside a stage in other code (the unwinder, the loader, the C library, where a lock may be
// held) and outside every stage, the capture is not resumed: the report goes out with the stages that completed and
// the process ends.
[[noreturn]] void on_nested_fault(int sig, const ucontext_t *uc) noexcept
{
    const unsigned owner_status = g_end_status.load(std::memory_order_relaxed);
    const unsigned status = owner_status != 0 ? owner_status : end_status(sig, 0);
    if (t_in_collect.load(std::memory_order_relaxed))
    {
        if (g_stage_name != nullptr && in_own_module(context_pc(uc)))
            ::siglongjmp(g_stage_jmp, 1);
        t_in_collect.store(false, std::memory_order_relaxed);
        // The stage the fault interrupted, or "collect" for a fault between two stages
        if (!g_capture.partial_stage[0])
        {
            copy_str(g_capture.partial_stage, sizeof(g_capture.partial_stage),
                     g_stage_name != nullptr ? g_stage_name : "collect");
            bump(g_c_partial);
        }
        g_capture.c_losers = g_c_losers ? g_c_losers->load() : 0;
        g_capture.c_torn = g_c_torn ? g_c_torn->load() : 0;
        g_capture.c_slots_full = g_c_slots_full ? g_c_slots_full->load() : 0;
        g_capture.c_filter_replaced = g_c_filter_replaced ? g_c_filter_replaced->load() : 0;
        g_capture.c_module_fallback = g_c_module_fallback ? g_c_module_fallback->load() : 0;
        g_capture.c_module_unknown = g_c_module_unknown ? g_c_module_unknown->load() : 0;
        g_capture.signature = compute_signature(g_capture);
        const size_t report_len = format_and_store_report();
        write_stderr(g_report, report_len);
        g_report_done.store(true, std::memory_order_release);
    }
    terminate_now(status);
}

// The handler of every captured signal, on the thread's alternate stack.
void on_signal(int sig, siginfo_t *info, void *ucv) noexcept
{
    // Saved before any call, so the value restored at the end is the interrupted code's
    const int saved_errno = errno;
    // abort() may have blocked every signal: a fault inside the capture must still reach this handler
    ::pthread_sigmask(SIG_UNBLOCK, &g_unblock, nullptr);
    // Re-armed first, so a second abort comes here too whatever reset the handler
    if (sig == SIGABRT)
        ::sigaction(SIGABRT, &g_action, nullptr);
    const ucontext_t *uc = static_cast<const ucontext_t *>(ucv);
    // This thread owns the crash already: the fault is inside its own capture or report
    if (g_owner.load(std::memory_order_acquire) == os::current_tid())
        on_nested_fault(sig, uc);
    FaultContext ctx;
    ctx.uc = uc;
    RawFault fault;
    fault.sig = sig;
    fault.info = info;
    fault.ctx = &ctx;
    handle_fault(fault, /*is_guard*/ false, ends_at_once(sig), nullptr);
    // Declined: the default action takes the signal
    pass_to_default(sig, info);
    errno = saved_errno;
}

// --- the thread's stacks ---------------------------------------------------------------------------

// The calling thread's stack bounds, and the gap below them that an overflow faults in: the kernel's stack guard gap
// for the initial thread, whose stack grows on demand and for which no guard is reported, else the thread's guard
// size, at least one page.
void read_stack_bounds() noexcept
{
    pthread_attr_t attr;
    if (::pthread_getattr_np(::pthread_self(), &attr) != 0)
    {
        bump(g_c_stack_bounds_failed);
        return;
    }
    void *addr = nullptr;
    size_t size = 0;
    size_t guard = 0;
    const bool have_stack = ::pthread_attr_getstack(&attr, &addr, &size) == 0 && addr != nullptr && size > 0;
    if (::pthread_attr_getguardsize(&attr, &guard) != 0)
        guard = 0;
    ::pthread_attr_destroy(&attr);
    if (!have_stack)
    {
        bump(g_c_stack_bounds_failed);
        return;
    }
    t_stack.low = uint64_t(uintptr_t(addr));
    if (os::current_tid() == os::current_pid())
        t_stack.guard = g_initial_stack_gap;
    else
        t_stack.guard = guard > g_page ? guard : g_page;
}

// A 64 KB alternate signal stack for the calling thread, with an inaccessible page below it so a handler that
// overruns it faults instead of writing into the mapping below, registered with sigaltstack and unmapped at thread
// exit; and the thread's stack bounds. A thread that has both keeps them.
void apply_stack_guarantee() noexcept
{
    if (!t_stack.map)
    {
        const size_t map_size = kAltStackBytes + g_page;
        void *map = ::mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
        if (map == MAP_FAILED)
            bump(g_c_altstack_failed);
        else
        {
            ::mprotect(map, g_page, PROT_NONE);
            stack_t ss{};
            ss.ss_sp = static_cast<char *>(map) + g_page;
            ss.ss_size = kAltStackBytes;
            ss.ss_flags = 0;
            if (::sigaltstack(&ss, nullptr) == 0)
            {
                (void) &t_stack_releaser; // registers the unmap at thread exit
                t_stack.map = map;
                t_stack.map_size = map_size;
            }
            else
            {
                ::munmap(map, map_size);
                bump(g_c_altstack_failed);
            }
        }
    }
    if (t_stack.low == 0)
        read_stack_bounds();
}

// --- install ---------------------------------------------------------------------------------------

// The kernel's stack guard gap in bytes: /proc/sys/vm/stack_guard_gap pages (256 when it cannot be read), at least
// one page.
uint64_t read_stack_guard_gap() noexcept
{
    char buf[32];
    const long n = read_small_file("/proc/sys/vm/stack_guard_gap", buf, sizeof(buf));
    uint64_t pages = 256;
    if (n > 0)
    {
        pages = 0;
        for (long i = 0; i < n && buf[i] >= '0' && buf[i] <= '9'; ++i)
            pages = pages * 10 + uint64_t(buf[i] - '0');
    }
    const uint64_t gap = pages * g_page;
    return gap > g_page ? gap : uint64_t(g_page);
}

// The PRETTY_NAME of an os-release file, unquoted and without control characters, into `out`. False when the file
// has none.
bool read_pretty_name(const char *path, char *out, size_t cap) noexcept
{
    char buf[4096];
    if (cap == 0 || read_small_file(path, buf, sizeof(buf)) <= 0)
        return false;
    const char *p = find_line(buf, "PRETTY_NAME=");
    if (!p)
        return false;
    char quote = 0;
    if (*p == '"' || *p == '\'')
        quote = *p++;
    size_t len = 0;
    for (; *p && *p != '\n' && *p != quote; ++p)
    {
        char c = *p;
        if (c == '\\' && quote == '"' && p[1] && p[1] != '\n')
            c = *++p;
        if ((unsigned char) c < 0x20 || c == 0x7f)
            continue;
        if (len + 1 < cap)
            out[len++] = c;
    }
    out[len] = '\0';
    return len > 0;
}

// The report's OS line: the distribution, the kernel, the packaging, the C library and whether the unwinder finds
// frames through _dl_find_object (lock-free) or dl_iterate_phdr (the loader's lock). The distribution's name gives
// way first when the line is too long.
void prepare_os_line(bool lock_free_unwinder) noexcept
{
    const char *appimage = std::getenv("APPIMAGE");
    const char *flatpak = std::getenv("FLATPAK_ID");
    const bool in_flatpak = flatpak && flatpak[0];
    char distro[sizeof(g_os_line)];
    // Inside a Flatpak /etc/os-release names the runtime; the host's own is under /run/host
    if (!(in_flatpak && read_pretty_name("/run/host/os-release", distro, sizeof(distro))) &&
        !read_pretty_name("/etc/os-release", distro, sizeof(distro)) &&
        !read_pretty_name("/usr/lib/os-release", distro, sizeof(distro)))
        copy_str(distro, sizeof(distro), "Linux");

    char tail[sizeof(g_os_line)];
    Appender t(tail, sizeof(tail));
    utsname uts;
    if (::uname(&uts) == 0)
        t.str(", kernel ").str(uts.release);
    t.str(", ").str(appimage && appimage[0] ? "AppImage" : (in_flatpak ? "Flatpak" : "native"));
    t.str(", ").str(g_libc_version);
    t.str(", unwinder ").str(lock_free_unwinder ? "dl_find_object" : "dl_iterate_phdr");

    const size_t room = sizeof(g_os_line) - 1 > t.len() ? sizeof(g_os_line) - 1 - t.len() : 0;
    Appender line(g_os_line, sizeof(g_os_line));
    line.strn(distro, room).str(tail);
}

// preFlight's own module from the module table, by the address of install(): module 0 of every report.
void read_own_module() noexcept
{
    const uint32_t idx = g_module_table_active.load(std::memory_order_acquire);
    if (idx <= 1)
    {
        const ModuleTableBuf &b = g_module_table[idx];
        const uint32_t count = b.count.load(std::memory_order_acquire);
        const int i = find_module(b.entries, count < kModuleTableCap ? count : kModuleTableCap,
                                  uint64_t(reinterpret_cast<uintptr_t>(&install)));
        if (i >= 0)
        {
            g_own_module = b.entries[i];
            return;
        }
    }
    bump(g_c_own_module_unknown); // `what` literals print as "?" and the signature has no own frames
}

// The crash-path counters, kept as pointers so the handler bumps them without the registry, and listed in every
// [COUNTER] block.
void register_counters()
{
    g_c_losers = &DbgCounters::inst().reg("CRASH_LOSERS", true);
    g_c_torn = &DbgCounters::inst().reg("CRASH_TORN_SKIPPED", true);
    g_c_slots_full = &DbgCounters::inst().reg("CRASH_SLOTS_FULL", true);
    g_c_filter_replaced = &DbgCounters::inst().reg("CRASH_FILTER_REPLACED", true);
    g_c_partial = &DbgCounters::inst().reg("CRASH_CAPTURE_PARTIAL", true);
    g_c_settings_overflow = &DbgCounters::inst().reg("CRASH_SETTINGS_OVERFLOW", true);
    g_c_guard_reports = &DbgCounters::inst().reg("CRASH_GUARD_REPORTS", true);
    g_c_guard_flush_skipped = &DbgCounters::inst().reg("CRASH_GUARD_FLUSH_SKIPPED", true);
    g_c_guard_write_failed = &DbgCounters::inst().reg("CRASH_GUARD_WRITE_FAILED", true);
    g_c_guard_dropped = &DbgCounters::inst().reg("CRASH_GUARD_REPORT_DROPPED", true);
    g_c_owner_taken_from_guard = &DbgCounters::inst().reg("CRASH_OWNER_TAKEN_FROM_GUARD", true);
    g_c_pending_open_failed = &DbgCounters::inst().reg("CRASH_PENDING_OPEN_FAILED", true);
    g_c_pending_skipped_debugger = &DbgCounters::inst().reg("CRASH_PENDING_SKIPPED_DEBUGGER", true);
    g_c_module_fallback = &DbgCounters::inst().reg("CRASH_MODULE_FALLBACK", true);
    g_c_module_unknown = &DbgCounters::inst().reg("CRASH_MODULE_UNKNOWN", true);
    g_c_module_refresh_skipped = &DbgCounters::inst().reg("CRASH_MODULE_REFRESH_SKIPPED", true);
    g_c_module_refresh_failed = &DbgCounters::inst().reg("CRASH_MODULE_REFRESH_FAILED", true);
    g_c_module_table_full = &DbgCounters::inst().reg("CRASH_MODULE_TABLE_FULL", true);
    g_c_cpp_exception_guard = &DbgCounters::inst().reg("CRASH_CPP_EXCEPTION_GUARD", true);
    g_c_helper_launched = &DbgCounters::inst().reg("CRASH_DUMP_HELPER_LAUNCHED", true);
    g_c_helper_spawn_failed = &DbgCounters::inst().reg("CRASH_DUMP_HELPER_SPAWN_FAILED", true);
    g_c_helper_timeout = &DbgCounters::inst().reg("CRASH_DUMP_HELPER_TIMEOUT", true);
    g_c_altstack_failed = &DbgCounters::inst().reg("CRASH_ALTSTACK_FAILED", true);
    g_c_stack_bounds_failed = &DbgCounters::inst().reg("CRASH_STACK_BOUNDS_FAILED", true);
    g_c_handler_install_failed = &DbgCounters::inst().reg("CRASH_HANDLER_INSTALL_FAILED", true);
    g_c_own_module_unknown = &DbgCounters::inst().reg("CRASH_OWN_MODULE_UNKNOWN", true);
    g_c_pc_unreadable = &DbgCounters::inst().reg("CRASH_PC_UNREADABLE", true);
}

// The handler for every captured signal, with SA_NODEFER so a fault inside the capture re-enters it, and the set of
// hardware signals it unblocks first.
void install_handlers() noexcept
{
    std::memset(&g_action, 0, sizeof(g_action));
    g_action.sa_sigaction = on_signal;
    g_action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&g_action.sa_mask);
    sigemptyset(&g_unblock);
    for (int sig : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP})
        sigaddset(&g_unblock, sig);
    for (int sig : kSignals)
        if (::sigaction(sig, &g_action, nullptr) != 0)
            bump(g_c_handler_install_failed); // that signal keeps the kernel's default action and writes no report
}

} // namespace

namespace detail
{

// A caught C++ exception through the owner protocol, its stack the catch-site frames in `ctx`. The guard path returns
// once the report is in the pending file; the other ends the process, and returns only when the capture declined.
void handle_caught_exception(const FaultContext &ctx, bool is_guard, CaughtException &caught) noexcept
{
    RawFault fault;
    fault.ctx = &ctx;
    handle_fault(fault, is_guard, /*force_terminate*/ !is_guard, &caught);
}

// SIGTERM and SIGHUP are taken where each is found at its default action. One the launcher ignores (nohup) cannot
// end the process and stays ignored; one another handler owns stays with that handler and is counted. SA_NODEFER
// delivers the handler's own raise at once; SA_RESTART keeps a blocking call whole where the handler returns.
void install_end_handlers()
{
    g_c_end_signal_not_hooked = &DbgCounters::inst().reg("CRASH_END_SIGNAL_NOT_HOOKED", true);
    struct sigaction action;
    std::memset(&action, 0, sizeof(action));
    action.sa_handler = on_end_signal;
    action.sa_flags = SA_NODEFER | SA_RESTART;
    sigemptyset(&action.sa_mask);
    for (int sig : kEndSignals)
    {
        struct sigaction found;
        std::memset(&found, 0, sizeof(found));
        if (::sigaction(sig, nullptr, &found) != 0)
        {
            bump(g_c_handler_install_failed);
            continue;
        }
        const bool plain = (found.sa_flags & SA_SIGINFO) == 0;
        if (plain && found.sa_handler == SIG_IGN)
            continue;
        if (!plain || found.sa_handler != SIG_DFL)
        {
            bump(g_c_end_signal_not_hooked);
            continue;
        }
        if (::sigaction(sig, &action, nullptr) != 0)
            bump(g_c_handler_install_failed);
    }
}

} // namespace detail

// --- public API ------------------------------------------------------------------------------------

void install(const InstallParams &params)
{
    if (g_installed.exchange(true))
        return;
    {
        const char *off = std::getenv("PREFLIGHT_NO_CRASH_REPORT");
        if (off && off[0] == '1')
        {
            g_enabled.store(false, std::memory_order_release);
            return; // no handler and no files: the kernel's default action runs
        }
    }

    // Registered first, so every failure below is counted and every counter is in the [COUNTER] block.
    register_counters();

    g_kind = params.kind;
    g_started_by_crash_restart = params.started_by_crash_restart;
    g_pid = os::current_pid();
    g_main_tid = os::current_tid();
    g_own_start = os::own_start_time();
    g_id_seed = os::random_seed();
    g_qpc_freq = kTicksPerSecond;
    g_install_tick = os::monotonic_tick();
    {
        const long page = ::sysconf(_SC_PAGESIZE);
        g_page = page > 0 ? size_t(page) : 4096;
    }
    g_initial_stack_gap = read_stack_guard_gap();
    // The C library's version, for the version line and the OS line
    {
        const size_t n = ::confstr(_CS_GNU_LIBC_VERSION, g_libc_version, sizeof(g_libc_version));
        if (n == 0 || n > sizeof(g_libc_version))
            copy_str(g_libc_version, sizeof(g_libc_version), "glibc unknown");
    }
    // Read once here, so the crash path reads neither the environment nor the C library for it.
    {
        const char *allocator = std::getenv("PREFLIGHT_ALLOCATOR");
        if (allocator && allocator[0])
            copy_str(g_allocator, sizeof(g_allocator), allocator);
        else
            copy_str(g_allocator, sizeof(g_allocator), g_libc_version);
    }
    if (g_kind == ProcessKind::Console)
    {
        struct stat st;
        if (::fstat(STDERR_FILENO, &st) == 0)
            g_stderr_pipe = S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode);
    }
    detail::set_folder_roots(params.exe_dir, params.data_dir);

    // One unwinder call now, so the handler's opens no file; it also says whether the unwinder takes the loader's lock.
    prepare_os_line(warm_unwinder());

    // The module table, with the modules loaded so far (our own included); set_phase_running() and reassert_filter()
    // refresh it as more load.
    refresh_module_table();
    read_own_module();

    // Activity table: max(128, 2 x hardware_concurrency), slots cache-line aligned.
    const unsigned hw = std::thread::hardware_concurrency();
    g_hw_threads = hw;
    g_slot_count = hw * 2u > 128u ? size_t(hw) * 2u : 128u;
    g_slots = new ScopeSlot[g_slot_count];

    // Pre-open the pending file (creates the data directory if missing). Not under a debugger: stopping the debugger
    // ends the process without a clean exit, and the marker left behind would read as a crash at the next launch.
    if (debugger_attached())
        bump(g_c_pending_skipped_debugger);
    else
    {
        g_pending_handle = open_pending_file(g_kind, params.data_dir, g_own_start, g_pid, g_pending_path);
        // No pending file: a fault's report still goes to stderr (the console) and to the in-memory recovery (the
        // GUI), but nothing is left on disk for the next launch to collect, and a caught exception that would end
        // the process is left to its caller.
        if (g_pending_handle == os::invalid_file())
            bump(g_c_pending_open_failed);
    }

    // The installing thread's own alternate stack, before the handlers; other threads take theirs through
    // set_stack_guarantee().
    apply_stack_guarantee();
    install_handlers();
    install_end_handlers();
    // The end handler's calls are made once here, so its first run binds no symbol: the state byte is written again
    // as it stands, and a raise of signal 0 sends nothing.
    set_pending_state(g_pending_handle, kStateOpen);
    ::raise(0);
}

void reassert_filter()
{
    // Nothing before install: a binary that slices without install() has no pending file to write into.
    if (!g_installed.load(std::memory_order_acquire) || !g_enabled.load())
        return;
    for (int sig : kSignals)
    {
        struct sigaction prev;
        std::memset(&prev, 0, sizeof(prev));
        if (::sigaction(sig, &g_action, &prev) != 0)
        {
            bump(g_c_handler_install_failed);
            continue;
        }
        if (!(prev.sa_flags & SA_SIGINFO) || prev.sa_sigaction != on_signal)
            bump(g_c_filter_replaced);
    }
    // A slice start is a healthy thread: name the modules loaded since the last refresh
    refresh_module_table();
}

void set_stack_guarantee()
{
    // Nothing before install, and nothing with the off switch set: no part of the crash report acts then.
    if (!g_installed.load(std::memory_order_acquire) || !g_enabled.load(std::memory_order_acquire))
        return;
    apply_stack_guarantee();
}

// The exception filters have nothing to filter here: every fault reaches the signal handler. 0 continues the search.
long slicing_filter(struct _EXCEPTION_POINTERS *)
{
    return 0;
}

long guard_filter(struct _EXCEPTION_POINTERS *)
{
    return 0;
}

void terminate_now(unsigned code)
{
    ::_exit(int(code & 0xFFu));
}

} // namespace Luminary::crash

#endif // __linux__
