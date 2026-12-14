///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// The Linux pieces of the crash report's capture, shared between the Linux backend's translation units and the unit
// tests: the record a fault hands the stack walk, the frame matcher that cuts the handler's frames off an unwinder
// trace, the unwinder's warm-up, the GNU build-ID reader, the identity of one loaded object, and the owner protocol's
// entry for a caught C++ exception. Linux only. Not included by any shared call site.

#if defined(__linux__)

#include <link.h>
#include <ucontext.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "CrashCore.hpp"

namespace Luminary::crash::detail
{

struct CaughtException;

// Faults whose program counter could not be read, so the stack is frame #0 alone; registered at install.
extern std::atomic<uint64_t> *g_c_pc_unreadable;

// What FaultSource::context points to on Linux: a signal's saved registers, or the frames capture_caught took at the
// catch site of a C++ exception.
struct FaultContext
{
    const ucontext_t *uc = nullptr;   // the signal handler's third argument; null for a catch-site capture
    const uint64_t *frames = nullptr; // a catch-site capture's return addresses, innermost first
    size_t frame_count = 0;
    uint32_t frames_dropped = 0;   // capture_caught's own leading frames, left out of `frames`
    bool frames_truncated = false; // the catch-site trace filled its buffer, so outer frames may be missing
};

// --- stack -----------------------------------------------------------------------------------------

// The fault's stack from an unwinder trace taken inside the signal handler: `pc` as frame #0, then the trace's entries
// after the first one equal to `pc` (the entries before it are the handler's and the signal trampoline's), at most
// `cap` in all. `trace_full` says the trace filled its buffer. The stop reason: LimitReached when frames may be
// missing past `cap` or the trace's buffer, NoFunctionEntry when the trace holds `pc` as its last entry or not at all,
// so the stack is frame #0 alone; else Complete. Allocation-free.
size_t frames_below_pc(uint64_t pc, void *const *trace, size_t trace_count, bool trace_full, uint64_t *out, size_t cap,
                       WalkStop &stop) noexcept;

// Off the crash path, once at install: one backtrace() call, so the unwinder library is loaded before any fault and
// the handler's call opens no file. True when the C library exports _dl_find_object, the unwinder's lock-free way to
// find a frame's object; false means the unwinder may take the loader's lock.
bool warm_unwinder() noexcept;

// --- module identity -------------------------------------------------------------------------------

// The GNU build ID of a loaded object from its program headers (`phdr`, `phnum`) and its load bias (`load_bias`, the
// dl_phdr_info's dlpi_addr): the note named "GNU" of type NT_GNU_BUILD_ID in a PT_NOTE segment, the notes of each
// segment walked at that segment's alignment (8 when its p_align is 8, else 4). A PT_NOTE is read only when a
// readable PT_LOAD holds it. Copies the ID into `out` and returns its length; 0 when the object has none or its ID is
// longer than `cap`.
size_t read_build_id(uint64_t load_bias, const ElfW(Phdr) * phdr, size_t phnum, uint8_t *out, size_t cap) noexcept;

// The identity of one object dl_iterate_phdr reports: `base` is the loaded image's first byte (dlpi_addr plus the
// lowest PT_LOAD p_vaddr, which is 0 for a PIE or a shared object) and `size` runs to the end of the highest PT_LOAD,
// so a frame's offset plus the file's lowest p_vaddr is its address in the file; `file` is the file name part of
// `name` (may be null); the build ID through read_build_id. False when the object has no PT_LOAD segment.
bool object_identity(const dl_phdr_info &info, const char *name, ModuleIdentity &out) noexcept;

// --- defined by the handler's translation unit -----------------------------------------------------

// The owner protocol for a C++ exception a catch block hands over, its stack the frames in `ctx` (`uc` null, the
// first frame the catch site's return address, which is also the fault address). capture_caught has already dropped
// its own frames, so collect() takes the capture as not synthesized. The guard path returns once the report is in the
// pending file; the other ends the process and returns only when the capture declined. `caught.captured` says this
// thread took the capture.
void handle_caught_exception(const FaultContext &ctx, bool is_guard, CaughtException &caught) noexcept;

// Takes SIGTERM and SIGHUP where each is at its default action, so a signal that asks the process to end marks the
// session marker before the process ends by it. A signal found ignored is left ignored; one another handler owns is
// left with it and counted as CRASH_END_SIGNAL_NOT_HOOKED, which this registers.
void install_end_handlers();

// A fault at `addr` is a stack overflow: it lies in the `gap` bytes below `stack_low`, so stack_low - addr is 1 to gap.
// False when `stack_low` is 0 (the thread's stack bounds are unknown).
bool is_stack_overflow(uint64_t addr, uint64_t stack_low, uint64_t gap) noexcept;

// The status the process ends with: 128 plus `sig` for a signal, the low byte of `code` when `sig` is 0 (a synthetic
// end, such as a caught C++ exception).
unsigned end_status(int sig, uint32_t code) noexcept;

} // namespace Luminary::crash::detail

#endif // __linux__
