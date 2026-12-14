///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The crash report's Windows backend: install, the handlers and filters, the single-owner protocol, the fault
// record the core's collect() takes, the module table's refresh, the dump-only helper and the test hooks. The
// capture that runs inside a filter touches only static state prepared at install, takes no lock, allocates
// nothing and calls no printf-family, file-creation or loader function: it writes through the file install()
// pre-opened and names modules from the table refresh_module_table() fills on healthy threads.

#if defined(_WIN32)

#include "CrashInternal.hpp"
#include "CrashState.hpp"
#include "CrashFilesInternal.hpp"
#include "CrashReport.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <intrin.h> // __fastfail, __debugbreak

// EnumProcessModules as kernel32's K32EnumProcessModules, so the refresh needs no psapi.dll
#if !defined(PSAPI_VERSION)
#define PSAPI_VERSION 2
#endif
#include <psapi.h>

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace Luminary::crash
{

using namespace detail;

namespace
{

// The console writes the report to stderr after the file; the handle and its type are taken at install.
HANDLE g_stderr = nullptr;
DWORD g_stderr_type = FILE_TYPE_UNKNOWN;

LPTOP_LEVEL_EXCEPTION_FILTER g_installed_filter = nullptr;

// The static exception copies the out-of-process dump reads: written on the crash path, trivially destructible so
// they survive DLL_PROCESS_DETACH.
EXCEPTION_RECORD g_exc_record;
CONTEXT g_exc_context;
EXCEPTION_POINTERS g_exc_pointers;

// The dump-only helper of a GUI fault whose recovery would need the damaged heap: the executable, the fixed head of
// its command line and the crash folder, prepared at install, and the buffers the crash path fills without the heap
// (CreateProcessW needs a writable command line).
constexpr size_t kHelperPathCap = 1024; // wide characters of one path
constexpr size_t kHelperCmdCap = 4096;  // wide characters of the command line
// The faulting thread waits this long for the helper to write the dump and end the process, then ends the helper and
// the process itself. Below the 65 s after which a thread that faulted alongside ends the process. Safe range 10000
// to 60000.
constexpr DWORD kDumpHelperWaitMs = 60000;
wchar_t g_helper_exe[kHelperPathCap];
wchar_t g_helper_folder[kHelperPathCap];  // the crash folder, without a trailing separator
wchar_t g_helper_cmd_head[kHelperCmdCap]; // "<exe>" --no-single-instance --datadir "<dir>" --write-crash-dump "
wchar_t g_helper_cmd[kHelperCmdCap];
wchar_t g_helper_dmp[kHelperPathCap]; // <crash folder>\crash-<ID>.dmp
char g_dump_line[128];                // the report's dump: line
bool g_helper_ready = false;

int64_t qpc() noexcept
{
    LARGE_INTEGER t;
    ::QueryPerformanceCounter(&t);
    return t.QuadPart;
}

// Best-effort decode of the thrown C++ type's decorated name from a 0xE06D7363 record, into `out`.
void decode_cpp_type(const EXCEPTION_RECORD *rec, char *out, size_t cap) noexcept
{
    __try
    {
        if (rec->NumberParameters < 3)
            return;
        const uintptr_t throw_info = (uintptr_t) rec->ExceptionInformation[2];
        const uintptr_t image_base = rec->NumberParameters >= 4 ? (uintptr_t) rec->ExceptionInformation[3] : 0;
        if (!throw_info)
            return;
        // _ThrowInfo { int; int; int; int32 catchableTypeArray; } all offsets are image-relative on x64 and ARM64.
        const int32_t cta_rva = *reinterpret_cast<const int32_t *>(throw_info + 12);
        if (!cta_rva)
            return;
        const uint8_t *cta = reinterpret_cast<const uint8_t *>(image_base + cta_rva);
        const int32_t count = *reinterpret_cast<const int32_t *>(cta);
        if (count < 1)
            return;
        const int32_t ct_rva = *reinterpret_cast<const int32_t *>(cta + 4);
        const uint8_t *ct = reinterpret_cast<const uint8_t *>(image_base + ct_rva);
        // CatchableType { int; int32 typeDescriptor; ... }
        const int32_t td_rva = *reinterpret_cast<const int32_t *>(ct + 4);
        const char *name = reinterpret_cast<const char *>(image_base + td_rva + 16); // TypeDescriptor::name
        copy_str(out, cap, name);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

// The console writes the report to stderr after the file. A pipe is switched to non-blocking and
// written once, so a full pipe whose reader has gone cannot hold the process; a console or a file is
// written until done, within a bounded number of calls.
void write_stderr(const char *text, size_t len) noexcept
{
    if (g_kind != ProcessKind::Console || g_stderr == nullptr || g_stderr == INVALID_HANDLE_VALUE || len == 0)
        return;
    DWORD written = 0;
    if (g_stderr_type == FILE_TYPE_PIPE)
    {
        DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
        ::SetNamedPipeHandleState(g_stderr, &mode, nullptr, nullptr);
        ::WriteFile(g_stderr, text, DWORD(len), &written, nullptr);
        return;
    }
    size_t off = 0;
    for (int calls = 0; off < len && calls < 64; ++calls)
    {
        written = 0;
        if (!::WriteFile(g_stderr, text + off, DWORD(len - off), &written, nullptr) || written == 0)
            break;
        off += written;
    }
}

// --- dump-only helper ------------------------------------------------------------------------------

// Appends wide text to a fixed buffer, as Appender does for the report: no allocation, an overflow flagged and the
// rest dropped, the buffer always terminated.
class WideAppender
{
public:
    WideAppender(wchar_t *buf, size_t cap) noexcept : m_buf(buf), m_cap(cap)
    {
        if (m_cap)
            m_buf[0] = L'\0';
    }
    bool overflow() const noexcept { return m_overflow; }

    WideAppender &ch(wchar_t c) noexcept
    {
        if (m_len + 1 < m_cap)
        {
            m_buf[m_len++] = c;
            m_buf[m_len] = L'\0';
        }
        else
            m_overflow = true;
        return *this;
    }
    WideAppender &str(const wchar_t *s) noexcept
    {
        for (; s && *s; ++s)
            ch(*s);
        return *this;
    }
    WideAppender &ascii(const char *s) noexcept
    {
        for (; s && *s; ++s)
            ch(wchar_t((unsigned char) *s));
        return *this;
    }
    WideAppender &u(uint64_t v) noexcept
    {
        wchar_t t[20];
        int i = 0;
        do
        {
            t[i++] = wchar_t(L'0' + v % 10);
            v /= 10;
        } while (v);
        while (i)
            ch(t[--i]);
        return *this;
    }
    WideAppender &hex16(uint64_t v) noexcept
    {
        for (int shift = 60; shift >= 0; shift -= 4)
            ch(L"0123456789abcdef"[(v >> shift) & 0xF]);
        return *this;
    }
    // One argument quoted the way CommandLineToArgvW reads it back: a run of backslashes before the closing quote
    // is doubled. A Windows path holds no quote.
    WideAppender &quoted(const wchar_t *s) noexcept
    {
        ch(L'"');
        size_t backslashes = 0;
        for (; s && *s; ++s)
        {
            backslashes = *s == L'\\' ? backslashes + 1 : 0;
            ch(*s);
        }
        for (; backslashes; --backslashes)
            ch(L'\\');
        return ch(L'"');
    }

private:
    wchar_t *m_buf;
    size_t m_cap;
    size_t m_len = 0;
    bool m_overflow = false;
};

// UTF-8 into a fixed wide buffer, terminated. False when the text is empty or does not fit.
bool widen_into(const std::string &s, wchar_t *out, size_t cap) noexcept
{
    if (s.empty() || cap < 2)
        return false;
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out, int(cap - 1));
    if (n <= 0)
        return false;
    out[n] = L'\0';
    return true;
}

// At install, for the GUI: the executable, the crash folder (created) and the command line's fixed head. The crash
// path then appends only numbers and the dump's name. Anything that does not fit leaves the helper unprepared, and
// such a fault ends as before, its report saying the helper was not launched.
void prepare_dump_helper(const std::string &data_dir) noexcept
{
    const DWORD n = ::GetModuleFileNameW(nullptr, g_helper_exe, DWORD(kHelperPathCap));
    if (n == 0 || n >= kHelperPathCap || g_own_start == 0)
        return;
    wchar_t data_dir_w[kHelperPathCap];
    if (!widen_into(data_dir, data_dir_w, kHelperPathCap))
        return;
    try
    {
        // The folder the next launch moves the report into, so the dump lands beside it
        if (!widen_into(crash_folder(true), g_helper_folder, kHelperPathCap))
            return;
    }
    catch (...)
    {
        return;
    }
    size_t len = std::wcslen(g_helper_folder);
    while (len > 0 && (g_helper_folder[len - 1] == L'\\' || g_helper_folder[len - 1] == L'/'))
        g_helper_folder[--len] = L'\0';
    if (len == 0)
        return;
    // The helper runs on this process's data directory and never hands its arguments to a running instance
    WideAppender head(g_helper_cmd_head, kHelperCmdCap);
    head.quoted(g_helper_exe).str(L" --no-single-instance --datadir ").quoted(data_dir_w).str(L" --write-crash-dump \"");
    g_helper_ready = !head.overflow();
}

// Writes the report into the pending file again with one more line at its end, without the heap: the file is cut
// back to its header and the report, the line and the settings go in with one write, so the line is part of the
// report even when the settings follow it. The report itself is already on disk; a line the buffer has no room
// for, or a file that cannot be cut back, leaves it as it is.
void rewrite_report_with_line(size_t report_len, const char *line) noexcept
{
    const size_t n = std::strlen(line);
    if (report_len + n >= kReportCap)
        return;
    std::memcpy(g_report + report_len, line, n);
    g_report[report_len + n] = '\0';
    if (!detail::reset_pending_to_header(g_pending_handle))
        return;
    g_report_len.store(report_len + n, std::memory_order_release);
    write_report_to_pending(g_pending_handle, g_capture.crash_id, g_report, report_len + n, g_settings_written_ptr,
                            g_settings_written_len);
}

// A GUI fault the recovery cannot handle because the heap is damaged (heap corruption, a fault in the allocator or
// ntdll), with a report in the pending file: it gets a dump from the dump-only helper before the process ends.
bool wants_dump_helper() noexcept
{
    return g_kind == ProcessKind::Gui && g_pending_handle != os::invalid_file() &&
           (g_capture.code == 0xC0000374 || fault_in_allocator());
}

// The report line of a helper that did not start: "dump: helper not launched: <why>[ error <code>]".
const char *not_launched_line(const char *why, DWORD error) noexcept
{
    Appender line(g_dump_line, sizeof(g_dump_line));
    line.str("dump: helper not launched: ").str(why);
    if (error != 0)
        line.str(" error ").u(error);
    line.ch('\n');
    return g_dump_line;
}

// The dump-only helper, on the faulting thread after its report is on disk: the same executable started with
// --write-crash-dump "<pid> <start time> <thread> <exception pointers> <dump path>" writes this process's dump
// from outside (the exception pointers are the static copy handle_fault filled) and ends this process. Nothing here
// touches the allocator: the command line is built in static buffers, and CreateProcessW (and DeleteFileW after a
// timeout) take what they need from the system's own process heap, which the allocator proxy does not replace. The
// helper starts suspended, so the report's dump: line is written before it can end this process; a helper that has
// not ended this process within kDumpHelperWaitMs is ended, its partial dump deleted, and the line says it timed out.
void run_dump_helper(size_t report_len) noexcept
{
    if (!g_helper_ready)
    {
        bump(g_c_helper_spawn_failed);
        rewrite_report_with_line(report_len, not_launched_line("not prepared at start-up", 0));
        return;
    }
    WideAppender dmp(g_helper_dmp, kHelperPathCap);
    dmp.str(g_helper_folder).str(L"\\crash-").ascii(g_capture.crash_id).str(L".dmp");
    WideAppender cmd(g_helper_cmd, kHelperCmdCap);
    cmd.str(g_helper_cmd_head)
        .u(g_pid)
        .ch(L' ')
        .u(uint64_t(g_own_start))
        .ch(L' ')
        .u(g_capture.fault_tid)
        .str(L" 0x")
        .hex16(reinterpret_cast<uint64_t>(&g_exc_pointers))
        .ch(L' ')
        .str(g_helper_dmp)
        .ch(L'"');
    if (dmp.overflow() || cmd.overflow())
    {
        bump(g_c_helper_spawn_failed);
        rewrite_report_with_line(report_len, not_launched_line("the command line does not fit", 0));
        return;
    }

    STARTUPINFOW startup;
    std::memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION helper;
    std::memset(&helper, 0, sizeof(helper));
    if (!::CreateProcessW(g_helper_exe, g_helper_cmd, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr,
                          &startup, &helper))
    {
        const DWORD error = ::GetLastError();
        bump(g_c_helper_spawn_failed);
        rewrite_report_with_line(report_len, not_launched_line("CreateProcess failed,", error));
        return;
    }
    rewrite_report_with_line(report_len, "dump: helper launched\n");
    if (::ResumeThread(helper.hThread) == DWORD(-1))
    {
        const DWORD error = ::GetLastError();
        ::TerminateProcess(helper.hProcess, 1);
        ::WaitForSingleObject(helper.hProcess, 5000);
        ::CloseHandle(helper.hThread);
        ::CloseHandle(helper.hProcess);
        bump(g_c_helper_spawn_failed);
        rewrite_report_with_line(report_len, not_launched_line("ResumeThread failed,", error));
        return;
    }
    bump(g_c_helper_launched);
    ::CloseHandle(helper.hThread);

    // The helper ends this process once the dump is written; it returning first means it gave up
    if (::WaitForSingleObject(helper.hProcess, kDumpHelperWaitMs) != WAIT_OBJECT_0)
    {
        bump(g_c_helper_timeout);
        // Ended before the line is rewritten, so it cannot end this process halfway through the rewrite
        ::TerminateProcess(helper.hProcess, 1);
        if (::WaitForSingleObject(helper.hProcess, 5000) == WAIT_OBJECT_0)
        {
            ::DeleteFileW(g_helper_dmp); // a partial dump the notice must not name
            rewrite_report_with_line(report_len, "dump: helper timed out\n");
        }
    }
    ::CloseHandle(helper.hProcess);
}

// The fault as collect() takes it: the record's code, its name, address and access, a thrown C++ type, the context
// for the stack walk, and the thread, tick and UTC time of the capture.
void fill_fault_source(EXCEPTION_POINTERS *info, uint32_t tid, FaultSource &src) noexcept
{
    src.tid = tid;
    src.tick = qpc();
    {
        SYSTEMTIME now{};
        ::GetSystemTime(&now);
        src.utc[0] = now.wYear;
        src.utc[1] = now.wMonth;
        src.utc[2] = now.wDay;
        src.utc[3] = now.wHour;
        src.utc[4] = now.wMinute;
        src.utc[5] = now.wSecond;
        src.have_utc = true;
    }
    const EXCEPTION_RECORD *rec = info->ExceptionRecord;
    src.code = rec->ExceptionCode;
    src.code_name = exception_name(rec->ExceptionCode);
    src.fault_addr = reinterpret_cast<uint64_t>(rec->ExceptionAddress);
    if ((rec->ExceptionCode == 0xC0000005 || rec->ExceptionCode == 0xC0000006) && rec->NumberParameters >= 2)
    {
        src.has_access = true;
        src.access_kind = rec->ExceptionInformation[0];
        src.access_target = rec->ExceptionInformation[1];
    }
    if (rec->ExceptionCode == 0xE06D7363)
        decode_cpp_type(rec, src.cpp_type, sizeof(src.cpp_type));
    src.context = info->ContextRecord;
}

// The single-owner protocol and the write. Returns the filter verdict for the guard; otherwise it
// waits then terminates, or terminates (after the dump-only helper for a GUI fault with a damaged heap), and never
// returns. `synthetic` marks a context captured inside our own handler, and `caught` a C++ exception a catch block
// handed over.
long handle_fault(EXCEPTION_POINTERS *info, bool is_guard, bool force_terminate, bool synthetic,
                  CaughtException *caught = nullptr) noexcept
{
    // Before install() there is no pending file and nothing to write into: the guard keeps its own verdict, any
    // other fault passes on
    if (!g_installed.load(std::memory_order_acquire))
        return is_guard ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
    if (!g_enabled.load(std::memory_order_acquire))
        return EXCEPTION_CONTINUE_SEARCH; // off switch: let the process end, never unwind
    if (::IsDebuggerPresent())
        return EXCEPTION_CONTINUE_SEARCH; // the debugger stops at second chance with the frames intact

    const uint32_t tid = ::GetCurrentThreadId();
    uint32_t expected = 0;
    if (!g_owner.compare_exchange_strong(expected, tid, std::memory_order_acq_rel))
    {
        if (expected == tid)
            return is_guard ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH; // re-entry during capture
        // A loser, counted at once so the owner's report can name it. The guard returns its verdict.
        bump(g_c_losers);
        if (is_guard)
            return EXCEPTION_EXECUTE_HANDLER;
        // Every other loser waits at most 2 s. The CGAL guard (its capture, or its report's flush) releases the
        // owner without ending the process: the loser then takes the owner and writes its own report, and takes
        // it from a guard that still holds it once the 2 s are up. A real fault's owner never releases it; it
        // ends the process, so its report being complete ends the wait early.
        bool owner = false;
        for (int i = 0; i < 20 && !owner && !g_report_done.load(std::memory_order_acquire); ++i)
        {
            ::Sleep(100);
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
            // A real fault owns the crash. The UI thread does not wait on it (it would block the recovery), except
            // while the dump-only helper writes the dump, which no recovery follows. Any other loser waits for the
            // owner to end the process, and ends it itself only once the owner's own watchdog has run out and a
            // margin more: the parked owner's current deadline (extended by the UI's heartbeats, capped at 180 s,
            // flat once the recovery has started), or 60 s from now while its capture or its helper still runs.
            if (tid != g_main_tid || g_dump_helper_running.load(std::memory_order_acquire))
            {
                if (g_qpc_freq > 0)
                {
                    const int64_t margin = 5 * g_qpc_freq;
                    const int64_t unparked = qpc() + 60 * g_qpc_freq;
                    for (;;)
                    {
                        ::Sleep(100);
                        const int64_t parked = park_deadline();
                        if (qpc() >= (parked != 0 ? parked : unparked) + margin)
                            break;
                    }
                }
                else
                    for (int i = 0; i < 630; ++i)
                        ::Sleep(100);
            }
            terminate_now(info->ExceptionRecord->ExceptionCode);
        }
        // The owner now: it writes the report, so it is not one of the losers
        if (g_c_losers)
            g_c_losers->fetch_sub(1, std::memory_order_relaxed);
        bump(g_c_owner_taken_from_guard);
    }

    // Winner. A guard report not yet flushed is cut out of the pending file first, so the file holds this
    // report only; the handled fault it described is counted as dropped.
    g_guard_owner_tid.store(is_guard ? tid : 0, std::memory_order_release);
    if (g_guard_report_pending.exchange(false, std::memory_order_acq_rel))
    {
        detail::reset_pending_to_header(g_pending_handle);
        bump(g_c_guard_dropped);
    }

    // Tainted before the capture, so every taint gate closes as soon as a real fault is being handled and
    // the GUI's "tainted, never requested" deadline also covers a capture that blocks. The CGAL guard
    // never taints (it recovers, and a taint would make the GUI restart).
    if (!is_guard)
        g_tainted.store(true, std::memory_order_release);
    FaultSource src;
    fill_fault_source(info, tid, src);
    collect(src, is_guard, synthetic, caught);

    // Keep the fault's record and context in static memory for the out-of-process dump.
    g_exc_record = *info->ExceptionRecord;
    g_exc_context = *info->ContextRecord;
    g_exc_pointers.ExceptionRecord = &g_exc_record;
    g_exc_pointers.ContextRecord = &g_exc_context;

    // The report leaves room for the one dump line rewrite_report_with_line adds, also after a report that was cut
    // short
    static_assert(kReportCap > sizeof(g_dump_line), "the report buffer must be larger than the dump line");
    const size_t report_len = format_report(g_capture, g_report, kReportCap - sizeof(g_dump_line));
    g_report_len.store(report_len, std::memory_order_release);
    write_report_to_pending(g_pending_handle, g_capture.crash_id, g_report, report_len, g_settings_written_ptr,
                            g_settings_written_len);
    if (is_guard)
    {
        // The CGAL boolean guard is a deliberate recovery: it never waits or terminates, and never taints
        // (a taint would make the GUI restart). Release the owner so a later real fault can capture, unless
        // a loser has taken it over meanwhile. flush_guard_report() moves the report out of the pending
        // file once the guard has recovered.
        g_guard_report_pending.store(true, std::memory_order_release);
        release_guard_owner(tid);
        return EXCEPTION_EXECUTE_HANDLER;
    }

    write_stderr(g_report, report_len); // the console only; after the file
    // Known before the report reads as done, so a thread that faulted alongside (the UI thread included) waits for
    // the helper instead of ending the process under it. Such a fault never waits for the recovery.
    const bool dump_helper = wants_dump_helper();
    if (dump_helper)
        g_dump_helper_running.store(true, std::memory_order_release);
    g_report_done.store(true, std::memory_order_release);

    if (!force_terminate && should_wait_for_recovery(tid))
    {
        // Park: the UI thread copies the report, saves the recovery copy, and restarts, then ends the
        // process. The watchdog that ends it if the UI never finishes has three phases:
        //   parked:     60 s from the park, if the UI never gets to the recovery;
        //   deferred:   each recovery heartbeat (while the UI defers for an open modal loop) moves it to 60 s
        //               from that heartbeat, to no more than 180 s from the fault;
        //   recovering: once recovery_started(), a flat kRecoveryCapSeconds from that call.
        if (g_qpc_freq > 0)
        {
            const int64_t start = qpc();
            // The heartbeat base first, then the cap: a loser that sees the cap reads a valid deadline.
            g_watchdog_extend.store(start, std::memory_order_release);
            g_park_cap.store(start + 180 * g_qpc_freq, std::memory_order_release);
            g_recovery_requested.store(true, std::memory_order_release);
            while (qpc() < park_deadline())
                ::Sleep(100);
        }
        else
        {
            g_recovery_requested.store(true, std::memory_order_release);
            for (int i = 0; i < 600; ++i)
                ::Sleep(100);
        }
        terminate_now(info->ExceptionRecord->ExceptionCode);
    }
    // No recovery: a GUI fault with a damaged heap first has the dump-only helper write the dump the restart
    // writes for a recovered fault
    if (dump_helper)
        run_dump_helper(report_len);
    terminate_now(info->ExceptionRecord->ExceptionCode);
}

LONG WINAPI top_level_filter(EXCEPTION_POINTERS *info) noexcept
{
    return handle_fault(info, /*is_guard*/ false, /*force_terminate*/ false, /*synthetic*/ false);
}

LONG CALLBACK heap_vectored_handler(EXCEPTION_POINTERS *info) noexcept
{
    // Act only on heap corruption; tbbmalloc's probes raise 0xC0000005 and never reach here. Heap
    // corruption always writes and terminates: recovery would need the damaged heap.
    if (info->ExceptionRecord->ExceptionCode == 0xC0000374)
        handle_fault(info, false, /*force_terminate*/ true, /*synthetic*/ false);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Synthesizes an EXCEPTION_POINTERS from the current context for the CRT handlers (abort, terminate,
// purecall, invalid parameter) and runs the write-and-terminate path. Not inlined, so its frame is the
// one recorded at install and skipped.
[[noreturn]] __declspec(noinline) void capture_synthetic(uint32_t code) noexcept
{
    // Local, not static: two concurrent CRT faults each capture their own context (handle_fault copies it
    // into static storage under the owner), so neither walks the other's registers.
    CONTEXT ctx;
    EXCEPTION_RECORD rec;
    EXCEPTION_POINTERS ptrs;
    ::RtlCaptureContext(&ctx);
    std::memset(&rec, 0, sizeof(rec));
    rec.ExceptionCode = code;
#if defined(_M_ARM64)
    rec.ExceptionAddress = reinterpret_cast<void *>(ctx.Pc);
#else
    rec.ExceptionAddress = reinterpret_cast<void *>(ctx.Rip);
#endif
    ptrs.ExceptionRecord = &rec;
    ptrs.ContextRecord = &ctx;
    handle_fault(&ptrs, false, /*force_terminate*/ true, /*synthetic*/ true);
    // handle_fault only returns when it declined (the off switch, a debugger, or a re-entry during the
    // capture): fall back to the default fatal path so the debugger breaks at the fault and Windows Error
    // Reporting records it.
    if (::IsDebuggerPresent())
        __debugbreak();
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

// 64 KB reserved past a stack overflow, so the capture has room to run on the calling thread.
void apply_stack_guarantee() noexcept
{
    ULONG guarantee = 64 * 1024;
    ::SetThreadStackGuarantee(&guarantee);
}

// Distinct synthetic codes so the report names the CRT fault instead of mislabelling it a hardware one;
// exception_name() labels each.
constexpr uint32_t kCodeAbort = 0xE0000101;        // abort / std::terminate
constexpr uint32_t kCodePurecall = 0xE0000102;     // pure virtual call
constexpr uint32_t kCodeInvalidParam = 0xE0000103; // invalid CRT parameter

void on_sigabrt(int) noexcept
{
    std::signal(SIGABRT, on_sigabrt); // re-arm first, so a second abort becomes a loser rather than fast-fail
    capture_synthetic(kCodeAbort);
}

void on_purecall() noexcept
{
    capture_synthetic(kCodePurecall);
}

void on_invalid_parameter(const wchar_t *, const wchar_t *, const wchar_t *, unsigned, uintptr_t) noexcept
{
    capture_synthetic(kCodeInvalidParam);
}

constexpr uint32_t kCodeCppException = 0xE06D7363; // the code the C++ runtime raises a throw with

} // namespace

namespace detail
{

// Off the crash path only (it takes the loader lock): the loaded modules in load order, the first
// kModuleTableCap of them, each with its file name and identity, sorted by base into the inactive buffer,
// which then becomes the active one. A refresh that finds another one running skips.
void refresh_module_table() noexcept
{
    if (g_module_refreshing.exchange(true, std::memory_order_acq_rel))
    {
        bump(g_c_module_refresh_skipped);
        return;
    }
    // A load or unload on another thread can fail the enumeration while it reads the loader's list: three tries.
    // The table then keeps the previous refresh, and the crash path walks the loader's list for what it lacks.
    HMODULE handles[kModuleTableCap];
    DWORD needed = 0;
    bool listed = false;
    for (int attempt = 0; attempt < 3 && !listed; ++attempt)
        listed = ::EnumProcessModules(::GetCurrentProcess(), handles, DWORD(sizeof(handles)), &needed) != 0;
    if (!listed)
    {
        bump(g_c_module_refresh_failed);
        g_module_refreshing.store(false, std::memory_order_release);
        return;
    }
    size_t n = needed / sizeof(HMODULE);
    if (n > kModuleTableCap)
    {
        n = kModuleTableCap; // the array holds the first by load order
        bump(g_c_module_table_full);
    }

    const uint32_t idx = g_module_table_active.load(std::memory_order_acquire) == 0 ? 1u : 0u;
    ModuleTableBuf &b = g_module_table[idx];
    b.seq.fetch_add(1, std::memory_order_release); // -> odd
    std::atomic_thread_fence(std::memory_order_release);
    size_t count = 0;
    for (size_t i = 0; i < n; ++i)
    {
        // A module unloaded since the enumeration has no file name or no readable header: left out
        wchar_t pathw[1024];
        if (::GetModuleFileNameW(handles[i], pathw, DWORD(sizeof(pathw) / sizeof(pathw[0]))) == 0)
            continue;
        const wchar_t *leaf = pathw;
        for (const wchar_t *p = pathw; *p; ++p)
            if (*p == L'\\' || *p == L'/')
                leaf = p + 1;
        char name[MAX_PATH] = {0};
        ::WideCharToMultiByte(CP_UTF8, 0, leaf, -1, name, sizeof(name), nullptr, nullptr);
        ModuleIdentity &m = b.entries[count];
        m = ModuleIdentity{};
        if (!read_module_identity(handles[i], name[0] ? name : nullptr, m))
            continue;
        ++count;
    }
    std::sort(b.entries, b.entries + count,
              [](const ModuleIdentity &x, const ModuleIdentity &y) { return x.base < y.base; });
    b.count.store(uint32_t(count), std::memory_order_release);
    b.seq.fetch_add(1, std::memory_order_release); // -> even
    g_module_table_active.store(idx, std::memory_order_release);
    g_module_refreshing.store(false, std::memory_order_release);
}

// The stack stage's walk: the unwind data from the fault's context, the stack pointer bounded by the faulting thread's
// stack.
size_t walk_fault_stack(const FaultSource &src, uint64_t *out, size_t cap, WalkStop &stop) noexcept
{
    const NT_TIB *tib = reinterpret_cast<const NT_TIB *>(::NtCurrentTeb());
    const uint64_t low = reinterpret_cast<uint64_t>(tib->StackLimit);
    const uint64_t high = reinterpret_cast<uint64_t>(tib->StackBase);
    return walk_stack(*static_cast<const CONTEXT *>(src.context), low, high, out, cap, stop);
}

// The loader's list read without its lock, for a module the table does not hold.
bool module_from_loader(uint64_t addr, ModuleIdentity &out) noexcept
{
    return module_by_peb_walk(addr, out);
}

// The static EXCEPTION_POINTERS handle_fault fills, which the out-of-process dump reads with ClientPointers.
uint64_t exception_pointers_address() noexcept
{
    return reinterpret_cast<uint64_t>(&g_exc_pointers);
}

// A C++ exception a catch block hands over: the current context, as capture_synthetic takes it, through the owner
// protocol. Not inlined, so its frame is the one recorded at install and skipped, and the stack starts at the
// catch site. The guard path returns once the report is in the pending file; the other ends the process and
// returns only when handle_fault declined. True when this thread took the capture.
__declspec(noinline) bool capture_caught(bool is_guard, const char *type, const char *what) noexcept
{
    CONTEXT ctx;
    EXCEPTION_RECORD rec;
    EXCEPTION_POINTERS ptrs;
    ::RtlCaptureContext(&ctx);
    std::memset(&rec, 0, sizeof(rec));
    rec.ExceptionCode = kCodeCppException;
#if defined(_M_ARM64)
    rec.ExceptionAddress = reinterpret_cast<void *>(ctx.Pc);
#else
    rec.ExceptionAddress = reinterpret_cast<void *>(ctx.Rip);
#endif
    ptrs.ExceptionRecord = &rec;
    ptrs.ContextRecord = &ctx;
    CaughtException caught;
    caught.type = type;
    caught.what = what;
    handle_fault(&ptrs, is_guard, /*force_terminate*/ !is_guard, /*synthetic*/ true, &caught);
    return caught.captured;
}

} // namespace detail

namespace
{

#if defined(_M_ARM64)
// Returns the end of the code an ARM64 unwind record covers. The record has no end address, only a length in 4-byte
// instructions: bits 2 to 12 of its second word when its Flag (bits 0 and 1) is 1 or 2 (packed unwind data), or bits
// 0 to 17 of the first word of the .xdata record that the second word points to when the Flag is 0. Returns 0 for a
// length of 0 and for Flag 3, which links a jump island to another record and never covers a handler's own address.
uint64_t arm64_function_end(DWORD64 image_base, const RUNTIME_FUNCTION &rf) noexcept
{
    const DWORD flag = rf.UnwindData & 3;
    DWORD words = 0;
    if (flag == 1 || flag == 2)
        words = (rf.UnwindData >> 2) & 0x7FF;
    else if (flag == 0)
        words = *reinterpret_cast<const DWORD *>(image_base + rf.UnwindData) & 0x3FFFF;
    return words != 0 ? image_base + rf.BeginAddress + uint64_t(words) * 4 : 0;
}
#endif

// Records the code range of one of our handler functions, so its frame is skipped in a synthesized
// context. An incremental-link jump thunk (E9 rel32 on x64, B imm26 on ARM64) is followed to the function body.
void record_handler(uint64_t fn) noexcept
{
    if (!fn || g_handler_count >= kMaxHandlers)
        return;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(fn);
#if defined(_M_ARM64)
    uint32_t insn = 0;
    std::memcpy(&insn, p, sizeof(insn));
    if ((insn & 0xFC000000u) == 0x14000000u)
    {
        // imm26 is a signed count of 4-byte instructions from the branch
        int64_t words = int64_t(insn & 0x03FFFFFFu);
        if (words & 0x02000000)
            words -= 0x04000000;
        fn = fn + uint64_t(words * 4);
    }
    DWORD64 image_base = 0;
    PRUNTIME_FUNCTION rf = ::RtlLookupFunctionEntry(fn, &image_base, nullptr);
    if (!rf)
        return;
    const uint64_t end = arm64_function_end(image_base, *rf);
    if (end == 0)
        return;
    g_handlers[g_handler_count].begin = image_base + rf->BeginAddress;
    g_handlers[g_handler_count].end = end;
#else
    if (p[0] == 0xE9)
    {
        int32_t rel = 0;
        std::memcpy(&rel, p + 1, sizeof(rel));
        fn = fn + 5 + int64_t(rel);
    }
    DWORD64 image_base = 0;
    PRUNTIME_FUNCTION rf = ::RtlLookupFunctionEntry(fn, &image_base, nullptr);
    if (!rf)
        return;
    g_handlers[g_handler_count].begin = image_base + rf->BeginAddress;
    g_handlers[g_handler_count].end = image_base + rf->EndAddress;
#endif
    g_handler_count = g_handler_count + 1;
}

} // namespace

// --- public API ------------------------------------------------------------------------------------

void install(const InstallParams &params)
{
    if (g_installed.exchange(true))
        return;
    {
        char off[8] = {0};
        ::GetEnvironmentVariableA("PREFLIGHT_NO_CRASH_REPORT", off, sizeof(off));
        if (off[0] == '1')
        {
            g_enabled.store(false, std::memory_order_release);
            return; // no capture and no files
        }
    }

    g_kind = params.kind;
    g_started_by_crash_restart = params.started_by_crash_restart;
    g_pid = ::GetCurrentProcessId();
    g_main_tid = ::GetCurrentThreadId();
    g_own_start = own_start_time();
    g_id_seed = os::random_seed();
    {
        LARGE_INTEGER f{};
        ::QueryPerformanceFrequency(&f);
        g_qpc_freq = f.QuadPart;
        LARGE_INTEGER t{};
        ::QueryPerformanceCounter(&t);
        g_install_tick = t.QuadPart;
    }
    // Read once here, so the crash path reads neither the environment nor the loader for them.
    ::GetEnvironmentVariableA("PREFLIGHT_ALLOCATOR", g_allocator, sizeof(g_allocator));
    {
        HMODULE self = nullptr;
        if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 reinterpret_cast<LPCWSTR>(&install), &self) &&
            self)
        {
            wchar_t pathw[MAX_PATH];
            char path[MAX_PATH] = {0};
            if (::GetModuleFileNameW(self, pathw, MAX_PATH))
                ::WideCharToMultiByte(CP_UTF8, 0, pathw, -1, path, sizeof(path), nullptr, nullptr);
            read_module_identity(self, path[0] ? path : nullptr, g_own_module);
            g_own_module.base = reinterpret_cast<uint64_t>(self);
        }
    }
    if (g_kind == ProcessKind::Console)
    {
        g_stderr = ::GetStdHandle(STD_ERROR_HANDLE);
        if (g_stderr != nullptr && g_stderr != INVALID_HANDLE_VALUE)
            g_stderr_type = ::GetFileType(g_stderr);
    }
    detail::set_folder_roots(params.exe_dir, params.data_dir);
    // The GUI's dump-only helper, for a fault whose recovery would need the damaged heap
    if (g_kind == ProcessKind::Gui)
        prepare_dump_helper(params.data_dir);

    // Register the crash-path counters so they appear in the [COUNTER] block, keeping the pointers.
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

    // The module table, with the modules loaded so far (our own included); set_phase_running() and
    // reassert_filter() refresh it as more load.
    refresh_module_table();

    // Activity table: max(128, 2 x hardware_concurrency), slots cache-line aligned.
    const unsigned hw = std::thread::hardware_concurrency();
    g_hw_threads = hw;
    g_slot_count = hw * 2u > 128u ? size_t(hw) * 2u : 128u;
    g_slots = new ScopeSlot[g_slot_count];

    // Pre-open the pending file (creates the data directory if missing). Not under a debugger: stopping the
    // debugger ends the process without a clean exit, and the marker left behind would read as a crash at the
    // next launch. Without the file, as when it cannot be opened, a fault's report still goes to stderr (the console)
    // and to the in-memory recovery (the GUI), but nothing is left on disk for the next launch to collect, a GUI
    // fault on a damaged heap gets no dump, and a caught exception that would end the process is left to its caller.
    if (::IsDebuggerPresent())
        bump(g_c_pending_skipped_debugger);
    else
    {
        g_pending_handle = open_pending_file(g_kind, params.data_dir, g_own_start, g_pid, g_pending_path);
        if (g_pending_handle == os::invalid_file())
            bump(g_c_pending_open_failed); // no pending file: the report reaches stderr and the recovery only
    }

    // The handlers, process-wide.
    g_installed_filter = top_level_filter;
    ::SetUnhandledExceptionFilter(top_level_filter);
    ::AddVectoredExceptionHandler(0 /* last */, heap_vectored_handler);
    std::signal(SIGABRT, on_sigabrt);
    _set_purecall_handler(on_purecall);
    _set_invalid_parameter_handler(on_invalid_parameter);

    // The handler frames a synthesized context starts with.
    record_handler(reinterpret_cast<uint64_t>(&capture_synthetic));
    record_handler(reinterpret_cast<uint64_t>(&on_sigabrt));
    record_handler(reinterpret_cast<uint64_t>(&on_purecall));
    record_handler(reinterpret_cast<uint64_t>(&on_invalid_parameter));
    record_handler(reinterpret_cast<uint64_t>(&capture_caught));
    record_handler(reinterpret_cast<uint64_t>(&report_cpp_exception_and_end));
    record_handler(reinterpret_cast<uint64_t>(&report_cpp_exception_guarded));

    // The installing thread's own guarantee; other threads take theirs through set_stack_guarantee().
    apply_stack_guarantee();
}

void reassert_filter()
{
    // Nothing before install: a binary that slices without install() has no pending file to write into.
    if (!g_installed.load(std::memory_order_acquire) || !g_enabled.load())
        return;
    LPTOP_LEVEL_EXCEPTION_FILTER prev = ::SetUnhandledExceptionFilter(top_level_filter);
    if (prev != top_level_filter && prev != g_installed_filter)
        bump(g_c_filter_replaced);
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

long slicing_filter(struct _EXCEPTION_POINTERS *info)
{
    return handle_fault(reinterpret_cast<EXCEPTION_POINTERS *>(info), /*is_guard*/ false,
                        /*force_terminate*/ false, /*synthetic*/ false);
}

long guard_filter(struct _EXCEPTION_POINTERS *info)
{
    return handle_fault(reinterpret_cast<EXCEPTION_POINTERS *>(info), /*is_guard*/ true,
                        /*force_terminate*/ false, /*synthetic*/ false);
}

void terminate_now(unsigned code)
{
    ::TerminateProcess(::GetCurrentProcess(), code);
    for (;;)
        ::Sleep(1000); // unreachable; satisfies [[noreturn]]
}

// --- test hooks ------------------------------------------------------------------------------------

#if defined(PREFLIGHT_TEST_HOOKS)
extern "C" int __cdecl _purecall(void); // invoking it calls the installed purecall handler

namespace
{

// av_concurrent: every worker of one loop arrives at the barrier and then all fault together, so the
// single-owner protocol and the loser count are exercised under real contention. The barrier releases
// on quiescence (do_av_concurrent), then every waiter dereferences the same null target.
std::atomic<int> g_barrier{0};
std::atomic<bool> g_release{false}; // set by the first waiter to leave, by quiescence or cap; releases them all
volatile int *g_null_target = nullptr;

// Every kind but av_read, av_write and av_concurrent fires once per process: the first thread at the point sets
// this and fires, every later one returns. The C runtime resets the SIGABRT handler to the default before
// calling it, so a second thread aborting before the first one's handler has re-armed it would end the process
// with no report. The av_* kinds fire on every thread that reaches the point: av_concurrent needs them all, and
// each exercises the single-owner protocol.
std::atomic<bool> g_test_fired{false};

__declspec(noinline) void do_av_read()
{
    volatile int *p = g_null_target;
    volatile int sink = *p;
    (void) sink;
}

__declspec(noinline) void do_av_write()
{
    volatile int *p = g_null_target;
    *p = 1;
}

__declspec(noinline) void do_av_concurrent()
{
    // The report's loser count is a snapshot taken during the owner's capture, which on the console ends the
    // process in about a millisecond, so the waiters must fault within microseconds of each other: they spin,
    // never sleep (a sleep releases them a scheduler quantum apart). The thread running the step may never reach
    // the point, so no fixed arrival count is waited for. Each arrived thread spins on g_release and on the
    // arrival count. A thread leaves when it sees the count unchanged for 50 ms with at least two arrived, or
    // 1 s past its own arrival; the first to leave, for either reason, sets g_release, and every spinning thread
    // faults at once. A dozen threads spinning for up to a second is acceptable for a test hook.
    // The pipeline notes are test-hook breadcrumbs: a test run's report shows the barrier's timeline.
    LARGE_INTEGER freq{};
    ::QueryPerformanceFrequency(&freq);
    const int arrivals = g_barrier.fetch_add(1, std::memory_order_acq_rel) + 1;
    note_pipeline("av_concurrent arrived", 0, 0, arrivals);
    const int64_t arrived = qpc();
    const int64_t quiet = freq.QuadPart / 20;    // 50 ms
    const int64_t cap = arrived + freq.QuadPart; // 1 s
    int last = g_barrier.load(std::memory_order_acquire);
    int64_t changed = arrived;
    while (!g_release.load(std::memory_order_acquire))
    {
        const int64_t now = qpc();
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
        YieldProcessor();
    }
    do_av_write();
}

// The recursion has no exit on purpose: the stack_overflow kind must exhaust the stack.
#pragma warning(push)
#pragma warning(disable : 4717)
__declspec(noinline) void do_stack_overflow(volatile char *probe)
{
    volatile char frame[4096];
    frame[0] = probe ? probe[0] : 1;
    do_stack_overflow(frame);
}
#pragma warning(pop)

__declspec(noinline) void do_heap_corrupt()
{
    // A double free on the process heap, the one the acceptance line names: it surfaces as 0xC0000374
    // through the vectored handler, or as an access violation in ntdll, both of which write and terminate.
    HANDLE heap = ::GetProcessHeap();
    void *p = ::HeapAlloc(heap, 0, 64);
    ::HeapFree(heap, 0, p);
    ::HeapFree(heap, 0, p);
    // A store after the last call, so it is not a tail call and this frame stays under the runtime's frames
    volatile int sink = 0;
    sink = 1;
    (void) sink;
}

__declspec(noinline) void do_alloc_fault()
{
    // An overwritten free-list link in a freed block: a garbage pointer is stored where the allocator keeps the link
    // to the next free block, then two allocations make the allocator pop the overwritten link and fault inside
    // tbbmalloc.dll as it walks the free list. The tbbmalloc proxy routes these malloc calls to tbbmalloc.
    void *p = std::malloc(64);
    std::free(p);
    *reinterpret_cast<void **>(p) = reinterpret_cast<void *>(0x184cdf1);
    volatile void *sink = std::malloc(64);
    sink = std::malloc(64);
    (void) sink;
}

const char *g_test_kind = nullptr; // parsed once
char g_test_kind_buf[32];
char g_test_point_buf[32];
std::once_flag g_test_parse_once;

void parse_test_env_once() noexcept
{
    char env[64] = {0};
    if (!::GetEnvironmentVariableA("PREFLIGHT_CRASH_TEST", env, sizeof(env)))
        return;
    char *at = std::strchr(env, '@');
    if (!at)
        return;
    *at = '\0';
    copy_str(g_test_kind_buf, sizeof(g_test_kind_buf), env);
    copy_str(g_test_point_buf, sizeof(g_test_point_buf), at + 1);
    g_test_kind = g_test_kind_buf;
}

// Worker test points run concurrently: call_once makes every caller wait until the parse is complete
// and then see its result.
void parse_test_env() noexcept
{
    std::call_once(g_test_parse_once, parse_test_env_once);
}

} // namespace

void crash_test_point(const char *point)
{
    parse_test_env();
    if (!g_test_kind || std::strcmp(point, g_test_point_buf) != 0)
        return;
    const char *k = g_test_kind;
    if (std::strncmp(k, "av_", 3) != 0 && g_test_fired.exchange(true, std::memory_order_acq_rel))
        return;
    // Written after the dispatch, so no branch ends in a tail call: this frame stays on the stack, the first
    // preFlight frame under the runtime frames a CRT handler's report drops.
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
        // Corrupt one pipeline `what` to a bad pointer (the formatter must show it as "?") and force a
        // capture stage to fault (the per-stage guard must mark the report partial), then fault.
        g_pipeline_ring.push(PipelineEntry{qpc(), 0, reinterpret_cast<const char *>(0x1), 0, 0});
        g_test_capture_fault = true;
        do_av_write();
    }
    else if (std::strcmp(k, "abort") == 0)
        std::abort();
    else if (std::strcmp(k, "terminate") == 0)
        std::terminate();
    else if (std::strcmp(k, "purecall") == 0)
        _purecall(); // invokes the installed purecall handler directly
    else if (std::strcmp(k, "invalid_param") == 0)
    {
        char dst[4];
        ::strcpy_s(dst, 0, "x"); // count 0 with a non-empty source trips the invalid-parameter handler
    }
    else if (std::strcmp(k, "cpp_unhandled") == 0)
        throw std::runtime_error("crash test");
    else if (std::strcmp(k, "heap_corrupt") == 0)
        do_heap_corrupt();
    else if (std::strcmp(k, "alloc_fault") == 0)
        do_alloc_fault();
    sink = 1;
    (void) sink;
}
#endif // PREFLIGHT_TEST_HOOKS

} // namespace Luminary::crash

#endif // _WIN32
