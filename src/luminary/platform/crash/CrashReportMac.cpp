///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's macOS entry: install, the signal handler that hands a fault to the core's collect(), the
// single-owner protocol between faulting threads, the park that waits for the GUI's recovery, each registered
// thread's alternate signal stack, the end of the process and the OS line. The handler runs on the alternate stack and
// touches only static memory prepared at install: it takes no lock, allocates nothing, uses no stdio, throws nothing
// and makes only async-signal-safe calls; it calls no dlopen and no dyld image function. A fault inside a capture
// stage re-enters the handler, which returns to the stage's jump point, or ends the process with the report written
// so far when the fault lies outside preFlight's own code, where a lock may be held.
//
// Darwin allocates a thread's block of thread_local variables with malloc the first time the thread touches one, so
// the handler decides from the slot table whether preFlight registered the faulting thread before it reads any
// thread_local. A fault on a thread preFlight did not register writes no report of ours and ends by its signal.
//
// A fault ends the process by its own signal, so the system's reporter writes its report beside ours: an instruction
// fault restores the default action and returns, so the instruction runs again; SIGABRT returns, and abort() raises
// it again itself; a sent signal is raised again under the default action. The recovered case parks inside the
// handler frame until the restart's SIGUSR2 or the watchdog ends the park, and then ends the same way.

#if defined(__APPLE__) && defined(PREFLIGHT_CRASH_REPORT)

#include "CrashInternalMac.hpp"
#include "CrashState.hpp"
#include "CrashFilesInternal.hpp"
#include "CrashReport.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <fcntl.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/ucontext.h> // the types only; <ucontext.h> refuses to compile without _XOPEN_SOURCE
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <new>
#include <thread>

namespace Luminary::crash
{

namespace detail
{

// Walks that could not be cut at the signal trampoline, so the stack is frame #0 alone; registered at install.
std::atomic<uint64_t> *g_c_trampoline_unknown = nullptr;
// Images a module table refresh left out because dyld's image list changed while it was read; registered at install.
std::atomic<uint64_t> *g_c_module_list_changed = nullptr;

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

// The signals the handler captures. SIGBUS carries most bad accesses here, SIGTRAP the brk of a failed runtime check
// on arm64.
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP};

// The alternate signal stack each registered thread gets, so the handler has room after a stack overflow; one
// inaccessible page is mapped below it. MINSIGSTKSZ is 32 KB on Apple Silicon. Safe range 64 KB to 1 MB.
constexpr size_t kAltStackBytes = 128 * 1024;

// os::monotonic_tick() counts nanoseconds.
constexpr int64_t kTicksPerSecond = 1000000000;

constexpr uint32_t kCodeCppException = 0xE06D7363; // the report's code for a caught C++ exception

// An access the fault does not tell apart, printed as "access of".
constexpr uint64_t kAccessUnknown = 2;

#if defined(__arm64__) || defined(__aarch64__)
constexpr const char *kArchName = "arm64";
constexpr size_t kDefaultPage = 16384;
#elif defined(__x86_64__)
constexpr const char *kArchName = "x86_64";
constexpr size_t kDefaultPage = 4096;
#else
constexpr const char *kArchName = "unknown";
constexpr size_t kDefaultPage = 4096;
#endif

struct sigaction g_action;     // the handler's registration, applied again by reassert_filter()
struct sigaction g_end_action; // SIGUSR2's: the restart's request that this process finish
sigset_t g_unblock;            // the hardware signals the handler unblocks first
bool g_stderr_pipe = false;    // the console's stderr is a pipe or a socket
size_t g_page = kDefaultPage;
// CTL_KERN, KERN_PROC, KERN_PROC_PID and this process's id, completed at install, for the debugger check
int g_proc_mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, 0};
char g_os_line[sizeof(CaptureState::os)];
char g_code_name[sizeof(CaptureState::code_name)]; // written by the owner only
// The exit status once the owner's report is written; 0 while the owner is a guard capture, which does not end
std::atomic<unsigned> g_end_status{0};
// The owner's signal, 0 for a caught C++ exception or a guard capture: a nested fault ends the process by it
std::atomic<int> g_end_signal{0};
// The thread running collect(), 0 outside it. A global rather than a thread_local, so the nested-fault path reads no
// thread_local before it knows the thread is inside its own capture; a thread that takes the owner over from a stuck
// guard marks itself, and the guard's thread clears only its own mark.
std::atomic<uint32_t> g_collect_tid{0};
// Set by SIGUSR2's handler: the restart asks this process to finish, and the parked owner ends its park.
std::atomic<bool> g_end_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free, "SIGUSR2's handler stores the flag from a signal handler");
// Set by a fault on a thread preFlight did not register: it writes no report, so the bare marker is the next launch's
// only sign of the crash, and a signal that asks the process to end leaves that marker alone.
std::atomic<bool> g_foreign_fault{false};

std::atomic<uint64_t> *g_c_altstack_failed = nullptr;
std::atomic<uint64_t> *g_c_stack_bounds_failed = nullptr;
std::atomic<uint64_t> *g_c_handler_install_failed = nullptr;
std::atomic<uint64_t> *g_c_own_module_unknown = nullptr;
std::atomic<uint64_t> *g_c_foreign_no_report = nullptr;
// Registered so a report's [COUNTER] block has the same rows on Linux and macOS; the macOS walk reads no code at the
// program counter, so nothing here counts an unreadable one.
std::atomic<uint64_t> *g_c_pc_unreadable = nullptr;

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

// The fault as the handler or a catch site hands it over.
struct RawFault
{
    int sig = 0; // the signal, or 0 for a caught C++ exception
    const siginfo_t *info = nullptr;
    const FaultContext *ctx = nullptr;
};

// How handle_fault leaves.
enum class FaultEnd
{
    Declined, // the off switch, a debugger or a re-entry: the default action takes the signal
    Returned, // the guard path: its report is in the pending file, or another fault owns the crash
    End,      // the process ends now: this report is written, or another fault's owner has not ended it in time
};

// How a signal ends the process once its report is written.
enum class SignalOrigin
{
    Instruction, // raised by the faulting instruction, which runs again once the handler returns
    Abort,       // abort(): the C library raises SIGABRT again under the default action once the handler returns
    Sent,        // raise, pthread_kill, kill or sigqueue, or a trap that left the program counter past itself
};

// --- small async-signal-safe helpers ---------------------------------------------------------------

// A debugger is attached: the kernel marks this process P_TRACED. One sysctl, safe in the handler.
bool debugger_attached() noexcept
{
    kinfo_proc info;
    std::memset(&info, 0, sizeof(info));
    size_t size = sizeof(info);
    if (::sysctl(g_proc_mib, 4, &info, &size, nullptr, 0) != 0 || size == 0)
        return false;
    return (info.kp_proc.p_flag & P_TRACED) != 0;
}

uint64_t context_pc(const ucontext_t *uc) noexcept
{
    if (!uc || !uc->uc_mcontext)
        return 0;
#if defined(__arm64__) || defined(__aarch64__)
    return uint64_t(uc->uc_mcontext->__ss.__pc);
#elif defined(__x86_64__)
    return uint64_t(uc->uc_mcontext->__ss.__rip);
#else
    return 0;
#endif
}

// Read (0), write (1) or execute (8), from the page fault's error code; unknown when the registers do not say, which
// is always so on arm64.
uint64_t access_kind_of(const ucontext_t *uc) noexcept
{
#if defined(__x86_64__)
    // Trap 14 is the page fault: its error code sets bit 1 for a write and bit 4 for an instruction fetch
    if (uc && uc->uc_mcontext && uc->uc_mcontext->__es.__trapno == 14)
    {
        const uint64_t err = uint64_t(uc->uc_mcontext->__es.__err);
        if (err & 0x10)
            return 8;
        return (err & 0x2) ? 1 : 0;
    }
#else
    (void) uc;
#endif
    return kAccessUnknown;
}

// An si_code that names a sender rather than the signal's own cause. Darwin numbers them from SI_USER (0x10001) up,
// so a hardware fault's code of 0 is not one of them.
bool sent_code(int code) noexcept
{
    return code == SI_USER || code == SI_QUEUE;
}

// An si_code whose si_addr is the address the access faulted at. Darwin fills si_addr of a SIGSEGV and a SIGBUS from
// the fault's address register, with a code from the Mach exception (1 and 2 for an unmapped and a protected
// address); a general-protection fault on x86-64 arrives with code 0 and si_addr 0.
bool page_fault_code(int sig, int code) noexcept
{
    return (sig == SIGSEGV || sig == SIGBUS) && code > 0 && !sent_code(code);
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
    default:
        return "signal";
    }
}

#define CRASH_SI_CODE(c) \
    case c:              \
        return #c;

// The si_code's POSIX name: the sender's (SI_USER, SI_QUEUE) or the signal's own; null when it has none, which on
// Darwin includes the code 0 that many hardware faults carry.
const char *si_code_name(int sig, int code) noexcept
{
    switch (code)
    {
        CRASH_SI_CODE(SI_USER)
        CRASH_SI_CODE(SI_QUEUE)
    default:
        break;
    }
    if (sig == SIGSEGV)
    {
        switch (code)
        {
            CRASH_SI_CODE(SEGV_MAPERR)
            CRASH_SI_CODE(SEGV_ACCERR)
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
        default:
            break;
        }
    }
    return nullptr;
}

#undef CRASH_SI_CODE

// The address lies in the gap below the calling thread's stack that an overflow faults in. Reads t_stack: called only
// on a registered thread.
bool stack_overflow_at(uint64_t addr) noexcept
{
    return is_stack_overflow(addr, t_stack.low, t_stack.guard);
}

// The instruction that faulted is in the C library: one of the libsystem images (the C library, the memory routines,
// the allocator, the kernel calls, the threads).
bool fault_in_c_library() noexcept
{
    const int m = g_capture.fault_module;
    if (m < 0 || size_t(m) >= g_capture.module_count)
        return false;
    return std::strncmp(g_capture.modules[m].file, "libsystem_", 10) == 0;
}

// Appends `suffix` to the terminated text in `buf` only when all of it fits.
void append_if_room(char *buf, size_t cap, const char *suffix) noexcept
{
    const size_t len = std::strlen(buf);
    const size_t add = std::strlen(suffix);
    if (len + add < cap)
        std::memcpy(buf + len, suffix, add + 1);
}

// The calling thread holds a slot of the activity table, so preFlight registered it, and the thread_local block of
// preFlight's image, which holds t_slot and t_stack, already exists for it. Reads only the slot table.
bool registered_thread(uint32_t tid) noexcept
{
    if (tid == 0 || g_slots == nullptr)
        return false;
    for (size_t i = 0; i < g_slot_count; ++i)
        if (g_slots[i].owner_tid.load(std::memory_order_acquire) == tid)
            return true;
    return false;
}

// --- the fault record ------------------------------------------------------------------------------

// The fault as collect() takes it: the code (the signal's number, or the C++ exception code), its name, the faulting
// instruction, the access and its target for a page fault, the context for the stack walk, and the thread, tick and
// UTC time of the capture. Runs on the owner only, which alone writes g_code_name, and only on a registered thread or
// in a catch block, where reading t_stack allocates nothing.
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
    // Only an access fault's si_addr is an access target: a general-protection fault arrives with code 0 and 0 there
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
        name.str(code_text).ch(' ').i(code);
    else
        name.str("si_code ").i(code);
    // A guard page is a protected mapping, which Darwin reports as SIGBUS; an unmapped address below it as SIGSEGV
    if ((f.sig == SIGSEGV || f.sig == SIGBUS) && page_fault && stack_overflow_at(addr))
        name.str(", stack overflow");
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

// --- the end of the process ------------------------------------------------------------------------

// The two names are equal, ASCII letters compared without case, so no locale function runs on the handler path.
bool same_name_ignoring_case(const char *a, const char *b) noexcept
{
    auto lower = [](unsigned char c)
    {
        return c >= 'A' && c <= 'Z' ? (unsigned char) (c + 32) : c;
    };
    for (; *a && *b; ++a, ++b)
        if (lower((unsigned char) *a) != lower((unsigned char) *b))
            return false;
    return *a == *b;
}

// The program counter lies in libsystem_kernel.dylib, the system-call stubs, where raise() and pthread_kill() are when
// the signal they send to their own thread arrives. The active buffer of the module table is read under its seqlock,
// as the core reads it; a buffer being rewritten is read again, and one that stays torn is counted and taken as the
// kernel's, so a signal of unknown origin is raised again and always ends the process.
bool pc_in_kernel_stubs(uint64_t pc) noexcept
{
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        const uint32_t idx = g_module_table_active.load(std::memory_order_acquire);
        if (idx > 1)
            return false; // no refresh has run
        const ModuleTableBuf &b = g_module_table[idx];
        const uint32_t s1 = b.seq.load(std::memory_order_acquire);
        if (s1 & 1u)
            continue;
        const uint32_t count = b.count.load(std::memory_order_acquire);
        const int i = find_module(b.entries, count < kModuleTableCap ? count : kModuleTableCap, pc);
        char file[sizeof(ModuleIdentity::file)];
        file[0] = '\0';
        if (i >= 0)
            copy_str(file, sizeof(file), b.entries[i].file);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (b.seq.load(std::memory_order_acquire) != s1)
            continue;
        return i >= 0 && same_name_ignoring_case(file, "libsystem_kernel.dylib");
    }
    bump(g_c_torn);
    return true;
}

// Where the signal came from, which decides how it ends the process. SIGABRT is abort()'s unless another process sent
// it. A sent si_code (SI_USER, SI_QUEUE) is a sender's. Darwin gives a signal sent with raise() or pthread_kill() the
// same si_code and si_pid as a real fault (measured on macOS 26.6 arm64: a raised SIGSEGV arrives with si_code 2 and
// si_pid 0, and the process goes on after the handler returns), so a program counter in libsystem_kernel.dylib, the
// system-call stub the sender stopped in, also makes it sent; a real fault inside those stubs is then raised again,
// which still ends the process. SIGTRAP on x86-64 is int3's, which leaves the program counter past the trap, so the
// instruction would not run again. Everything else was raised by the instruction at the program counter.
SignalOrigin origin_of(int sig, const siginfo_t *info, const ucontext_t *uc) noexcept
{
    if (sig == SIGABRT)
    {
        const pid_t sender = info ? info->si_pid : 0;
        return sender != 0 && sender != pid_t(g_pid) ? SignalOrigin::Sent : SignalOrigin::Abort;
    }
    if (!info || sent_code(info->si_code))
        return SignalOrigin::Sent;
#if defined(__x86_64__)
    if (sig == SIGTRAP)
        return SignalOrigin::Sent;
#endif
    if (pc_in_kernel_stubs(context_pc(uc)))
        return SignalOrigin::Sent;
    if (sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE || sig == SIGILL || sig == SIGTRAP)
        return SignalOrigin::Instruction;
    return SignalOrigin::Sent;
}

// Restores the default action of `sig`, for this process.
void restore_default(int sig) noexcept
{
    struct sigaction dfl;
    std::memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    ::sigaction(sig, &dfl, nullptr);
}

// Hands the signal to its default action, so the process dies by it and the system's reporter writes its report;
// under a debugger the instruction faults again and the debugger stops with the frames intact. An instruction fault
// returns from the handler with the default action restored, so the instruction runs again and the process dies by
// the original fault. SIGABRT returns too: Darwin's abort() restores the default action and raises SIGABRT again
// itself once the handler returns, so the handler re-arms nothing, the opposite of the Linux rule. A sent signal is
// raised again from here, so its report carries the handler's frames above the original ones.
void pass_to_default(int sig, SignalOrigin origin) noexcept
{
    restore_default(sig);
    if (origin == SignalOrigin::Sent)
        ::raise(sig);
}

// The signals that ask the process to end. SIGINT is not among them: the embedded Python takes it at its first use.
constexpr int kEndSignals[] = {SIGTERM, SIGHUP};

std::atomic<uint64_t> *g_c_end_signal_not_hooked = nullptr;

// A signal that asks the process to end. The session marker is marked first, unless a fault or a clean exit owns
// it, and only then is the signal handed to its default action, which ends the process with the status it has
// without this handler. Until then the handler stays registered, so a second signal of the same kind, on this
// thread or another, marks again instead of ending the process with the marker open. It may run on a thread preFlight
// did not register: it reads no thread_local and allocates nothing.
void on_end_signal(int sig) noexcept
{
    const int saved_errno = errno;
    // A fault on an unregistered thread wrote no report: its bare marker stays for the next launch to show
    if (!g_foreign_fault.load(std::memory_order_acquire))
        mark_ended_by_request();
    pass_to_default(sig, SignalOrigin::Sent);
    // Reached only where the default action does not end the process
    errno = saved_errno;
}

// Ends the process by the signal, once its report is written or another fault owns the crash: pass_to_default(),
// then the signal's exit status when a raised signal did not end the process.
void end_by_signal(int sig, SignalOrigin origin) noexcept
{
    pass_to_default(sig, origin);
    if (origin == SignalOrigin::Sent)
        terminate_now(end_status(sig, 0)); // not reached when the default action ended the process
}

// The status the process ends with: 128 plus the signal for a fault, the code's low byte for a caught exception.
unsigned end_status_of(const RawFault &f) noexcept
{
    return end_status(f.sig, kCodeCppException);
}

// --- the owner protocol ----------------------------------------------------------------------------

// The single-owner protocol and the write, on a registered thread or in a catch block. Returns Declined for the off
// switch, a debugger and a re-entry of a caught exception's capture; Returned on the guard path, once its report is in
// the pending file or another fault owns the crash; End for every other fault, once its report is written and any
// park for the recovery is over, or once another fault's owner has not ended the process in time. The caller then
// ends the process: the signal handler by the signal, a catch site with its code's low byte. A loser on the UI thread
// ends the process here at once. `caught` names a C++ exception a catch block handed over.
FaultEnd handle_fault(const RawFault &f, bool is_guard, bool force_terminate, CaughtException *caught) noexcept
{
    if (!g_enabled.load(std::memory_order_acquire))
        return FaultEnd::Declined;
    if (debugger_attached())
        return FaultEnd::Declined; // the debugger stops at the fault with the frames intact

    const unsigned status = end_status_of(f);
    const uint32_t tid = os::current_tid();
    uint32_t expected = 0;
    if (!g_owner.compare_exchange_strong(expected, tid, std::memory_order_acq_rel))
    {
        if (expected == tid)
            return FaultEnd::Declined; // re-entry during the capture
        // A loser, counted at once so the owner's report can name it. The guard returns.
        bump(g_c_losers);
        if (is_guard)
            return FaultEnd::Returned;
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
            // A real fault owns the crash. The UI thread does not wait on it (it would block the recovery) and ends
            // the process at once. Any other loser waits for the owner to end the process, and ends it itself only
            // once the owner's own watchdog has run out and a margin more: the parked owner's current deadline
            // (extended by the UI's heartbeats, capped at 180 s, flat once the recovery has started), or 60 s from now
            // while its capture still runs.
            if (tid == g_main_tid)
                terminate_now(status);
            const int64_t margin = 5 * g_qpc_freq;
            const int64_t unparked = os::monotonic_tick() + 60 * g_qpc_freq;
            for (;;)
            {
                os::sleep_ms(100);
                const int64_t parked = park_deadline();
                if (os::monotonic_tick() >= (parked != 0 ? parked : unparked) + margin)
                    break;
            }
            return FaultEnd::End;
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
    g_end_signal.store(is_guard ? 0 : f.sig, std::memory_order_relaxed);

    FaultSource src;
    fill_fault_source(f, tid, src);
    g_collect_tid.store(tid, std::memory_order_relaxed);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    collect(src, is_guard, /*synthetic*/ false, caught);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    {
        uint32_t mine = tid;
        g_collect_tid.compare_exchange_strong(mine, 0, std::memory_order_relaxed);
    }

    const size_t report_len = format_and_store_report();
    if (is_guard)
    {
        // A deliberate recovery: it never waits or terminates. The owner is released so a later real fault can
        // capture, unless a loser has taken it over meanwhile; flush_guard_report() moves the report out of the
        // pending file once the guard has recovered.
        g_guard_report_pending.store(true, std::memory_order_release);
        release_guard_owner(tid);
        return FaultEnd::Returned;
    }

    write_stderr(g_report, report_len); // the console only; after the file
    g_report_done.store(true, std::memory_order_release);

    if (!force_terminate && should_wait_for_recovery(tid))
    {
        // Park, inside the handler's frame so the handler can return once it ends: the UI thread copies the report,
        // saves the recovery copy and restarts, and the restart asks this process to finish with SIGUSR2, whose
        // handler sets g_end_requested. The watchdog that ends the park if the UI never finishes has three phases:
        //   parked:     60 s from the park, if the UI never gets to the recovery;
        //   deferred:   each recovery heartbeat (while the UI defers for an open modal loop) moves it to 60 s from
        //               that heartbeat, to no more than 180 s from the fault;
        //   recovering: once recovery_started(), a flat kRecoveryCapSeconds from that call.
        const int64_t start = os::monotonic_tick();
        // The heartbeat base first, then the cap: a loser that sees the cap reads a valid deadline.
        g_watchdog_extend.store(start, std::memory_order_release);
        g_park_cap.store(start + 180 * g_qpc_freq, std::memory_order_release);
        g_recovery_requested.store(true, std::memory_order_release);
        while (os::monotonic_tick() < park_deadline() && !g_end_requested.load(std::memory_order_acquire))
            os::sleep_ms(100);
    }
    return FaultEnd::End;
}

// The ends-at-once signals: abort() and every SIGABRT, and a trap instruction.
bool ends_at_once(int sig) noexcept
{
    return sig == SIGABRT || sig == SIGTRAP;
}

// The address lies in preFlight's own image.
bool in_own_module(uint64_t pc) noexcept
{
    return g_own_module.size != 0 && pc - g_own_module.base < g_own_module.size;
}

// Ends the process after a fault on the thread that owns the crash. The first fault's instruction lies below this
// frame and cannot run again from here, so the owner's signal is raised again under its default action and the process
// dies by it; a caught exception's capture ends with its code's low byte, a guard's by the nested fault's signal.
[[noreturn]] void end_after_nested_fault(int sig) noexcept
{
    const unsigned owner_status = g_end_status.load(std::memory_order_relaxed);
    const int owner_signal = g_end_signal.load(std::memory_order_relaxed);
    if (owner_status != 0 && owner_signal == 0)
        terminate_now(owner_status);
    const int end_signal = owner_signal != 0 ? owner_signal : sig;
    restore_default(end_signal);
    ::raise(end_signal);
    terminate_now(owner_status != 0 ? owner_status : end_status(sig, 0)); // the raised signal did not end it
}

// A fault on the thread that owns the crash. Inside this thread's capture (g_collect_tid) and a capture stage
// (g_stage_name set), with the program counter in preFlight's own code, it returns to the stage's jump point, so the
// report reads "capture partial at <stage>" and the capture goes on. Inside a stage in other code (the C library, the
// loader, where a lock may be held) and outside every stage, the capture is not resumed: the report goes out with the
// stages that completed and the process ends. g_stage_name and g_stage_jmp are thread_locals, read only once
// g_collect_tid says this thread is inside its own capture, which has already touched them.
[[noreturn]] void on_nested_fault(int sig, uint32_t tid, const ucontext_t *uc) noexcept
{
    if (g_collect_tid.load(std::memory_order_relaxed) == tid)
    {
        if (g_stage_name != nullptr && in_own_module(context_pc(uc)))
            ::siglongjmp(g_stage_jmp, 1);
        g_collect_tid.store(0, std::memory_order_relaxed);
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
    end_after_nested_fault(sig);
}

// A fault on a thread preFlight did not register (AppKit, Core Animation, a dispatch worker, a driver's). It writes no
// report of ours: the capture reads thread_locals, whose first touch on this thread would allocate. It enters no
// owner protocol, so a registered thread that faults at the same time still writes its report; while one owns the
// crash, this thread waits, as a loser off the UI thread does, until that owner ends the process or its watchdog and a
// margin have run out, so a foreign fault racing a registered one loses nothing but its own report. Then it ends the
// process by its signal, and the system's report, which holds every thread's stack, covers it; the pending file keeps
// its bare header, open again if a clean exit had marked it, so the next launch shows the crash from the marker. Reads
// only plain memory and makes no write but that state's.
void on_foreign_fault(int sig, const siginfo_t *info, const ucontext_t *uc) noexcept
{
    if (!g_enabled.load(std::memory_order_acquire) || debugger_attached())
    {
        pass_to_default(sig, origin_of(sig, info, uc));
        return;
    }
    bump(g_c_foreign_no_report);
    g_foreign_fault.store(true, std::memory_order_release);
    const int64_t margin = 5 * g_qpc_freq;
    const int64_t unparked = os::monotonic_tick() + 60 * g_qpc_freq;
    while (g_owner.load(std::memory_order_acquire) != 0)
    {
        os::sleep_ms(100);
        const int64_t parked = park_deadline();
        if (os::monotonic_tick() >= (parked != 0 ? parked : unparked) + margin)
            break;
    }
    // After a clean exit the pending file reads "exiting", which the next launch would delete without a notice, so it
    // is set back to open and the crash is shown. This takes atomics and one positioned write, as the end-signal
    // handler does.
    cancel_clean_exit();
    end_by_signal(sig, origin_of(sig, info, uc));
}

// The handler of every captured signal, on the thread's alternate stack (a foreign thread's own stack). The order is
// what keeps a foreign thread from allocating: the owner check and the slot-table lookup read only plain memory, and
// the first thread_local read (t_stack, t_slot, the stage records) comes after both, on the owner's nested path or in
// handle_fault on a registered thread. A thread that owns the crash without being registered got there through a catch
// block, whose capture has already touched its thread_locals.
void on_signal(int sig, siginfo_t *info, void *ucv) noexcept
{
    // Saved before any call, so the value restored at the end is the interrupted code's
    const int saved_errno = errno;
    // abort() blocks every other signal: a fault inside the capture must still reach this handler
    ::pthread_sigmask(SIG_UNBLOCK, &g_unblock, nullptr);
    const ucontext_t *uc = static_cast<const ucontext_t *>(ucv);
    const uint32_t tid = os::current_tid();
    // This thread owns the crash already: the fault is inside its own capture or report
    if (g_owner.load(std::memory_order_acquire) == tid)
        on_nested_fault(sig, tid, uc);
    if (!registered_thread(tid))
    {
        on_foreign_fault(sig, info, uc);
        errno = saved_errno;
        return;
    }
    FaultContext ctx;
    ctx.uc = uc;
    RawFault fault;
    fault.sig = sig;
    fault.info = info;
    fault.ctx = &ctx;
    if (handle_fault(fault, /*is_guard*/ false, ends_at_once(sig), nullptr) == FaultEnd::End)
        end_by_signal(sig, origin_of(sig, info, uc)); // returns for an instruction fault and for abort()
    else
        pass_to_default(sig, origin_of(sig, info, uc)); // declined: the default action takes the signal
    errno = saved_errno;
}

// The restart's request that this process finish (os::end_process): it only sets the flag the parked owner polls, so
// it is safe on whichever thread takes it.
void on_end_request(int, siginfo_t *, void *) noexcept
{
    g_end_requested.store(true, std::memory_order_release);
}

// --- the thread's stacks ---------------------------------------------------------------------------

// The calling thread's stack bounds, and the gap below them that an overflow faults in: one page for every thread,
// the main thread included, since the guard below a Darwin thread's stack is at least one page.
void read_stack_bounds() noexcept
{
    const pthread_t self = ::pthread_self();
    const uint64_t top = uint64_t(uintptr_t(::pthread_get_stackaddr_np(self)));
    const uint64_t size = uint64_t(::pthread_get_stacksize_np(self));
    if (top == 0 || size == 0 || size >= top)
    {
        bump(g_c_stack_bounds_failed);
        return;
    }
    t_stack.low = top - size;
    t_stack.guard = g_page;
}

// A 128 KB alternate signal stack for the calling thread, with an inaccessible page below it so a handler that
// overruns it faults instead of writing into the mapping below, registered with sigaltstack and unmapped at thread
// exit; and the thread's stack bounds. A thread that has both keeps them.
void apply_stack_guarantee() noexcept
{
    if (!t_stack.map)
    {
        const size_t map_size = kAltStackBytes + g_page;
        void *map = ::mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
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

// The executable runs from an application bundle: its resolved path holds ".app/Contents/".
bool executable_in_bundle() noexcept
{
    char raw[PATH_MAX];
    uint32_t size = sizeof(raw);
    if (::_NSGetExecutablePath(raw, &size) != 0)
        return false;
    char resolved[PATH_MAX];
    const char *path = ::realpath(raw, resolved) != nullptr ? resolved : raw;
    return std::strstr(path, ".app/Contents/") != nullptr;
}

// The report's OS line: the macOS version (kern.osproductversion), the architecture, and the packaging, "bundle" for
// an application bundle or "bare" for an executable run from a build tree.
void prepare_os_line() noexcept
{
    char version[32];
    size_t len = sizeof(version);
    if (::sysctlbyname("kern.osproductversion", version, &len, nullptr, 0) != 0 || len == 0)
        copy_str(version, sizeof(version), "unknown");
    else
        version[len < sizeof(version) ? len - 1 : sizeof(version) - 1] = '\0';
    Appender line(g_os_line, sizeof(g_os_line));
    line.str("macOS ").str(version).str(", ").str(kArchName).str(", ").str(executable_in_bundle() ? "bundle" : "bare");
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
    g_c_trampoline_unknown = &DbgCounters::inst().reg("CRASH_TRAMPOLINE_UNKNOWN", true);
    g_c_module_list_changed = &DbgCounters::inst().reg("CRASH_MODULE_LIST_CHANGED", true);
    g_c_apple_report_not_found = &DbgCounters::inst().reg("CRASH_APPLE_REPORT_NOT_FOUND", true);
    g_c_foreign_no_report = &DbgCounters::inst().reg("CRASH_FOREIGN_THREAD_NO_REPORT", true);
}

// The handler for every captured signal, with SA_NODEFER so a fault inside the capture re-enters it, and the set of
// hardware signals it unblocks first; and SIGUSR2's, which only sets g_end_requested, on the thread's own stack and
// with SA_RESTART so a blocking call it interrupts runs on whole.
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
            bump(g_c_handler_install_failed); // that signal keeps the default action and writes no report
    std::memset(&g_end_action, 0, sizeof(g_end_action));
    g_end_action.sa_sigaction = on_end_request;
    g_end_action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&g_end_action.sa_mask);
    // Without it SIGUSR2's default action ends a parked process at the restart's request, with no system report
    if (::sigaction(SIGUSR2, &g_end_action, nullptr) != 0)
        bump(g_c_handler_install_failed);
}

} // namespace

namespace detail
{

// A caught C++ exception through the owner protocol, its stack the catch-site frames in `ctx`. The guard path returns
// once the report is in the pending file; the other ends the process with the code's low byte, and returns only when
// the capture declined. A catch block is ordinary code, so the capture's thread_local reads are safe on any thread.
void handle_caught_exception(const FaultContext &ctx, bool is_guard, CaughtException &caught) noexcept
{
    RawFault fault;
    fault.ctx = &ctx;
    if (handle_fault(fault, is_guard, /*force_terminate*/ !is_guard, &caught) == FaultEnd::End)
        terminate_now(end_status_of(fault));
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
            return; // no handler and no files: the default action runs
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
        g_page = page > 0 ? size_t(page) : kDefaultPage;
    }
    // The debugger check's query, prepared once so the handler makes the one sysctl call
    g_proc_mib[3] = int(g_pid);
    // Read once here, so the crash path reads neither the environment nor the C library for it.
    {
        const char *allocator = std::getenv("PREFLIGHT_ALLOCATOR");
        if (allocator && allocator[0])
            copy_str(g_allocator, sizeof(g_allocator), allocator);
        else
            copy_str(g_allocator, sizeof(g_allocator), "libsystem_malloc");
    }
    if (g_kind == ProcessKind::Console)
    {
        struct stat st;
        if (::fstat(STDERR_FILENO, &st) == 0)
            g_stderr_pipe = S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode);
    }
    detail::set_folder_roots(params.exe_dir, params.data_dir);

    // One walk now, so whatever the handler's first walk would bind or cache happens before any fault. A walk that
    // names no frame shows in every report as a stack of frame #0 alone; the OS line carries no unwinder word.
    (void) warm_unwinder();
    prepare_os_line();

    // The module table, with the modules loaded so far (our own included); set_phase_running() and reassert_filter()
    // refresh it as more load.
    refresh_module_table();
    read_own_module();

    // Activity table: max(128, 2 x hardware_concurrency), slots cache-line aligned. operator new does not honour the
    // 64-byte alignment under -fno-aligned-allocation, so the table is allocated aligned and constructed in place.
    const unsigned hw = std::thread::hardware_concurrency();
    g_hw_threads = hw;
    {
        const size_t count = hw * 2u > 128u ? size_t(hw) * 2u : 128u;
        void *mem = nullptr;
        if (::posix_memalign(&mem, alignof(ScopeSlot), sizeof(ScopeSlot) * count) == 0 && mem != nullptr)
        {
            ScopeSlot *slots = static_cast<ScopeSlot *>(mem);
            for (size_t i = 0; i < count; ++i)
                new (slots + i) ScopeSlot;
            g_slots = slots;
            g_slot_count = count;
        }
        else
            bump(g_c_slots_full); // no activity table: every thread reads as unregistered and writes no report
    }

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
    {
        struct sigaction prev;
        std::memset(&prev, 0, sizeof(prev));
        if (::sigaction(SIGUSR2, &g_end_action, &prev) != 0)
            bump(g_c_handler_install_failed);
        else if (!(prev.sa_flags & SA_SIGINFO) || prev.sa_sigaction != on_end_request)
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

#endif // __APPLE__ && PREFLIGHT_CRASH_REPORT
