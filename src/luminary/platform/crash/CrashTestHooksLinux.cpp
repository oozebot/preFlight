///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's test hook on Linux: PREFLIGHT_CRASH_TEST=<kind>@<point>, read once per process, makes the
// process fault on purpose when it reaches the named point (slice, worker, ui, cleanup or cancel), so a run shows the
// report, the recovery and the restart at work. Each hardware fault comes from a noinline function named after its
// kind with a volatile target, and abort, terminate and the throw are raised in crash_test_point itself, so the
// report's first preFlight frame is a hook's. The kinds are av_read, av_write, av_concurrent, stack_overflow,
// capture_fault, abort, terminate, cpp_unhandled, fpe (an integer division by zero), heap_corrupt and alloc_fault;
// purecall and invalid_param log one line that they are not available here and do nothing. Compiled only in a
// test-hook build with the crash report; the restart drops the variable, so a restarted instance never inherits it.

#if defined(__linux__) && defined(PREFLIGHT_CRASH_REPORT) && defined(PREFLIGHT_TEST_HOOKS)

#include "CrashState.hpp"
#include "CrashReport.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <stdexcept>

namespace Luminary::crash
{

using namespace detail;

namespace
{

// os::monotonic_tick() counts nanoseconds.
constexpr int64_t kTicksPerSecond = 1000000000;

#if defined(__x86_64__) || defined(__i386__)
constexpr bool kIntDivTraps = true;
#else
constexpr bool kIntDivTraps = false; // an integer division by zero raises no signal here (AArch64 yields 0)
#endif

// The kinds this file does not raise: the MSVC runtime's handlers.
constexpr const char *kNotAvailable[] = {"purecall", "invalid_param"};

// av_concurrent: every worker of one loop arrives at the barrier and then all fault together, so the single-owner
// protocol and the loser count are exercised under real contention.
std::atomic<int> g_barrier{0};
std::atomic<bool> g_release{false}; // set by the first waiter to leave, by quiescence or cap; releases them all
// The pointer itself is volatile, so the compiler cannot fold it to null and replace the access with a trap.
volatile int *volatile g_null_target = nullptr;

// Every kind but the av_* ones fires once per process, on the first thread at the point, so a worker point raises one
// abort, one throw, one overflow or one not-available line; the av_* kinds fire on every thread that reaches it.
std::atomic<bool> g_test_fired{false};

// One pause of a spin-wait, which keeps the waiting thread on its core.
inline void spin_pause() noexcept
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}

__attribute__((noinline)) void do_av_read()
{
    volatile int *p = g_null_target;
    volatile int sink = *p;
    (void) sink;
}

__attribute__((noinline)) void do_av_write()
{
    volatile int *p = g_null_target;
    *p = 1;
}

__attribute__((noinline)) void do_av_concurrent()
{
    // Each arrived thread spins, never sleeps, until the arrival count has not changed for 50 ms with two or more
    // arrived, or 1 s has passed since its own arrival, so all of them fault within microseconds of each other.
    const int arrivals = g_barrier.fetch_add(1, std::memory_order_acq_rel) + 1;
    note_pipeline("av_concurrent arrived", 0, 0, arrivals);
    const int64_t arrived = os::monotonic_tick();
    const int64_t quiet = kTicksPerSecond / 20;    // 50 ms
    const int64_t cap = arrived + kTicksPerSecond; // 1 s
    int last = g_barrier.load(std::memory_order_acquire);
    int64_t changed = arrived;
    while (!g_release.load(std::memory_order_acquire))
    {
        const int64_t now = os::monotonic_tick();
        const int count = g_barrier.load(std::memory_order_acquire);
        if (now >= cap)
        {
            note_pipeline("av_concurrent released cap", 0, 0, count);
            g_release.store(true, std::memory_order_release);
            break;
        }
        if (count != last)
        {
            last = count;
            changed = now;
        }
        else if (count >= 2 && now - changed >= quiet)
        {
            note_pipeline("av_concurrent released quiet", 0, 0, count);
            g_release.store(true, std::memory_order_release);
            break;
        }
        spin_pause();
    }
    do_av_write();
}

// The recursion has no exit on purpose: the stack_overflow kind must exhaust the stack.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winfinite-recursion"
__attribute__((noinline)) void do_stack_overflow(volatile char *probe)
{
    volatile char frame[4096];
    frame[0] = probe ? probe[0] : 1;
    do_stack_overflow(frame);
}
#pragma GCC diagnostic pop

__attribute__((noinline)) void do_fpe()
{
    // Both operands are volatile, so the division is done at run time and the kernel raises SIGFPE with FPE_INTDIV.
    volatile int dividend = 1;
    volatile int divisor = 0;
    volatile int sink = dividend / divisor;
    (void) sink;
}

bool is_not_available(const char *kind) noexcept
{
    for (const char *name : kNotAvailable)
        if (std::strcmp(kind, name) == 0)
            return true;
    return false;
}

void log_not_available(const char *kind) noexcept
{
    std::fprintf(stderr, "preFlight crash test: the kind %s is not available on this platform\n", kind);
}

const char *g_test_kind = nullptr; // parsed once
char g_test_kind_buf[32];
char g_test_point_buf[32];
std::once_flag g_test_parse_once;

void parse_test_env_once() noexcept
{
    char env[64] = {0};
    const char *value = std::getenv("PREFLIGHT_CRASH_TEST");
    // A value too long for the buffer is ignored, never cut.
    if (!value || std::strlen(value) >= sizeof(env))
        return;
    copy_str(env, sizeof(env), value);
    char *at = std::strchr(env, '@');
    if (!at)
        return;
    *at = '\0';
    copy_str(g_test_kind_buf, sizeof(g_test_kind_buf), env);
    copy_str(g_test_point_buf, sizeof(g_test_point_buf), at + 1);
    g_test_kind = g_test_kind_buf;
}

// Worker test points run concurrently: call_once makes every caller wait until the parse is complete and then see
// its result.
void parse_test_env() noexcept
{
    std::call_once(g_test_parse_once, parse_test_env_once);
}

// A global escape hatch to force the compiler to emit the malloc calls
volatile void *volatile g_heap_escape = nullptr;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wuse-after-free"
#pragma GCC diagnostic ignored "-Wfree-nonheap-object"

__attribute__((noinline)) void do_heap_corrupt()
{
    char *p = static_cast<char *>(std::malloc(64));
    g_heap_escape = p;

    // Freeing an interior pointer is strictly illegal.
    // glibc catches this and immediately calls abort() (SIGABRT).
    std::free(p + 16);

    volatile int sink = 0;
    sink = 1;
    (void) sink;
}

__attribute__((noinline)) void do_alloc_fault()
{
    char *p = static_cast<char *>(std::malloc(64));
    g_heap_escape = p;
    std::free(p);

    // Overwrite the free-list link through a volatile pointer
    volatile void **vp = reinterpret_cast<volatile void **>(p);
    *vp = reinterpret_cast<void *>(0x1);

    // Reallocate to pop 'p' back out and force glibc to walk into 0x1
    char *q = static_cast<char *>(std::malloc(64));
    g_heap_escape = q;

    char *r = static_cast<char *>(std::malloc(64));
    g_heap_escape = r;

    volatile int sink = 0;
    sink = 1;
    (void) sink;
}
#pragma GCC diagnostic pop

} // namespace

void crash_test_point(const char *point)
{
    parse_test_env();
    if (!g_test_kind || std::strcmp(point, g_test_point_buf) != 0)
        return;
    const char *k = g_test_kind;
    if (std::strncmp(k, "av_", 3) != 0 && g_test_fired.exchange(true, std::memory_order_acq_rel))
        return;
    // Written after the dispatch, so no branch ends in a tail call and this frame stays on the stack, the first
    // preFlight frame under the C library's frames of abort and terminate.
    volatile int sink = 0;
    if (std::strcmp(k, "av_read") == 0)
        do_av_read();
    else if (std::strcmp(k, "av_write") == 0)
        do_av_write();
    else if (std::strcmp(k, "av_concurrent") == 0)
        do_av_concurrent();
    else if (std::strcmp(k, "stack_overflow") == 0)
        do_stack_overflow(nullptr);
    else if (std::strcmp(k, "capture_fault") == 0)
    {
        // Corrupts one pipeline `what` to a bad pointer, which the formatter shows as "?", and forces a capture
        // stage to fault, which marks the report partial, then faults.
        g_pipeline_ring.push(PipelineEntry{os::monotonic_tick(), 0, reinterpret_cast<const char *>(0x1), 0, 0});
        g_test_capture_fault = true;
        do_av_write();
    }
    else if (std::strcmp(k, "abort") == 0)
        std::abort();
    else if (std::strcmp(k, "terminate") == 0)
        std::terminate();
    else if (std::strcmp(k, "cpp_unhandled") == 0)
        throw std::runtime_error("crash test");
    else if (std::strcmp(k, "fpe") == 0)
    {
        if (kIntDivTraps)
            do_fpe();
        else
            log_not_available(k);
    }
    else if (std::strcmp(k, "heap_corrupt") == 0)
        do_heap_corrupt();
    else if (std::strcmp(k, "alloc_fault") == 0)
        do_alloc_fault();
    else if (is_not_available(k))
        log_not_available(k);
    sink = 1;
    (void) sink;
}

} // namespace Luminary::crash

#endif // __linux__ && PREFLIGHT_CRASH_REPORT && PREFLIGHT_TEST_HOOKS
