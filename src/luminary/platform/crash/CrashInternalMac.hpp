///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// The macOS pieces of the crash report's capture, shared between the macOS backend's translation units and the unit
// tests: the record a fault hands the stack walk, the frame matcher that cuts the handler's frames and the signal
// trampoline off a backtrace() taken in the handler, the walk's warm-up, the LC_UUID reader, the extent and identity
// of one loaded image, and the owner protocol's entry for a caught C++ exception. macOS only. Not included by any
// shared call site.

#if defined(__APPLE__) && defined(PREFLIGHT_CRASH_REPORT)

#include <mach-o/loader.h>
#include <sys/ucontext.h> // the types only; <ucontext.h> refuses to compile without _XOPEN_SOURCE

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "CrashCore.hpp"

namespace Luminary::crash::detail
{

struct CaughtException;

// Walks whose trace could not be cut at the signal trampoline because the module table named no
// libsystem_platform.dylib, so the stack is frame #0 alone; registered at install.
extern std::atomic<uint64_t> *g_c_trampoline_unknown;
// Images a module table refresh left out because dyld's image list changed while it was read; registered at install.
extern std::atomic<uint64_t> *g_c_module_list_changed;

// What FaultSource::context points to on macOS: a signal's saved registers, or the frames capture_caught took at the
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

// The fault's stack from a backtrace() trace taken inside the signal handler: `pc` as frame #0, then the trace's
// entries after the first one inside [tramp_begin, tramp_end), the extent of the module that holds the signal
// trampoline (the entries up to it are the handler's and the trampoline's own), an entry equal to `pc` right after it
// left out, at most `cap` in all. An empty range holds no entry. `trace_full` says the trace filled its buffer. The
// stop reason: LimitReached when frames may be missing past `cap` or the trace's buffer, NoFunctionEntry when no
// entry lies in the trampoline's module or none follows it, so the stack is frame #0 alone; else Complete.
// Allocation-free.
size_t frames_below_trampoline(uint64_t pc, void *const *trace, size_t trace_count, bool trace_full,
                               uint64_t tramp_begin, uint64_t tramp_end, uint64_t *out, size_t cap,
                               WalkStop &stop) noexcept;

// Off the crash path, once at install: one backtrace() call, so the walk's first call, and whatever it binds or
// caches, happens before any fault. True when the walk named a frame here.
bool warm_unwinder() noexcept;

// --- module identity -------------------------------------------------------------------------------

// The LC_UUID of a 64-bit Mach-O image from the `size` bytes at `header`: its mach_header_64 (MH_MAGIC_64, this
// machine's byte order) and the load commands after it, which must lie within `size` and each be at least 8 bytes and
// fit in what is left of them. An LC_UUID shorter than its 24 bytes is passed over. Copies the 16 bytes into `out` and
// returns true; false, `out` untouched, when the image has none or the bytes are not such an image. Reads nothing
// past `size`.
bool read_uuid(const uint8_t *header, size_t size, uint8_t out[16]) noexcept;

// The extent of a 64-bit Mach-O image from the `size` bytes at `header`, as linked (no slide): `vmaddr` is the start of
// its __TEXT segment, which holds the header, and `vmsize` runs over the image's own segments that follow it without a
// gap. A segment that maps nothing (no size or no initial protection, as __PAGEZERO) takes no part. The segments of an
// image in the shared cache lie apart, its __TEXT among the other images' code and its __LINKEDIT shared by all, so
// for such an image the extent is its __TEXT and no two images' extents overlap; for any other image it is the whole
// image. Without a __TEXT segment the lowest segment that maps memory starts it. False when the bytes are not such an
// image or it maps nothing.
bool image_extent(const uint8_t *header, size_t size, uint64_t &vmaddr, uint64_t &vmsize) noexcept;

// The identity of one loaded image: `base` is the extent's start plus `slide` (dyld's slide of that image), which is
// the image's header; `size` the extent's length, so a frame's offset plus the file's __TEXT vmaddr is its address in
// the file; `file` is the file name part of `name` (may be null); the LC_UUID as the 16-byte build_id. The load
// commands are read from the mapped header, sizeofcmds long. False when `header` is null or image_extent refuses it.
bool image_identity(const mach_header *header, intptr_t slide, const char *name, ModuleIdentity &out) noexcept;

// --- defined by the handler's translation unit -----------------------------------------------------

// The owner protocol for a C++ exception a catch block hands over, its stack the frames in `ctx` (`uc` null, the
// first frame the catch site's return address, which is also the fault address). capture_caught has already dropped
// its own frames, so collect() takes the capture as not synthesized. The guard path returns once the report is in the
// pending file; the other ends the process and returns only when the capture declined. `caught.captured` says this
// thread took the capture.
void handle_caught_exception(const FaultContext &ctx, bool is_guard, CaughtException &caught) noexcept;

// A fault at `addr` is a stack overflow: it lies in the `gap` bytes below `stack_low`, so stack_low - addr is 1 to gap.
// False when `stack_low` is 0 (the thread's stack bounds are unknown).
bool is_stack_overflow(uint64_t addr, uint64_t stack_low, uint64_t gap) noexcept;

// The status the process ends with, as a shell reports it: 128 plus `sig` for a signal, the low byte of `code` when
// `sig` is 0 (a synthetic end, such as a caught C++ exception).
unsigned end_status(int sig, uint32_t code) noexcept;

// Takes SIGTERM and SIGHUP where each is at its default action, so an end that one of them asks for marks the session
// marker before the process ends by the signal. Registers CRASH_END_SIGNAL_NOT_HOOKED, which counts a signal another
// handler owns. Called by install() once the pending file is open.
void install_end_handlers();

} // namespace Luminary::crash::detail

#endif // __APPLE__ && PREFLIGHT_CRASH_REPORT
