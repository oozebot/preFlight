///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2021 Tomáš Mészáros @tamasmeszaros
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "TryCatchSignal.hpp"

#ifdef _MSC_VER

#include <windows.h>

// A fault this guard handles is still written as a crash report.
#include "luminary/platform/crash/CrashReport.hpp"

static int signal_seh_filter(int sigcnt, const Luminary::SignalT *sigs, EXCEPTION_POINTERS *info)
{
    const unsigned long seh_code = info->ExceptionRecord->ExceptionCode;
    int ret = EXCEPTION_CONTINUE_SEARCH;

    for (int s = 0; s < sigcnt && ret != EXCEPTION_EXECUTE_HANDLER; ++s)
        switch (sigs[s])
        {
        case SIGSEGV:
            if (seh_code == STATUS_ACCESS_VIOLATION)
                ret = EXCEPTION_EXECUTE_HANDLER;
            break;
        case SIGILL:
            if (seh_code == STATUS_ILLEGAL_INSTRUCTION)
                ret = EXCEPTION_EXECUTE_HANDLER;
            break;
        case SIGFPE:
            if (seh_code == STATUS_FLOAT_DIVIDE_BY_ZERO || seh_code == STATUS_FLOAT_OVERFLOW ||
                seh_code == STATUS_FLOAT_UNDERFLOW || seh_code == STATUS_INTEGER_DIVIDE_BY_ZERO)
                ret = EXCEPTION_EXECUTE_HANDLER;
            break;
        default:
            ret = EXCEPTION_CONTINUE_SEARCH;
        }

    // A handled fault leaves a report flagged as handled by this guard; the guard still recovers, so
    // the filter's own verdict is kept whatever the report returns.
    if (ret == EXCEPTION_EXECUTE_HANDLER)
        Luminary::crash::guard_filter(info);

    return ret;
}

void Luminary::detail::try_catch_signal_seh(int sigcnt, const SignalT *sigs, std::function<void()> &&fn,
                                            std::function<void()> &&cfn)
{
    __try
    {
        fn();
    }
    __except (signal_seh_filter(sigcnt, sigs, GetExceptionInformation()))
    {
        // The guard has recovered: its report goes into the crash folder as a flagged file, and the pending
        // file reads as a bare session marker again
        Luminary::crash::flush_guard_report();
        cfn();
    }
}

#endif
