///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

// The Windows pieces of the crash report's capture, shared between the Windows backend's translation units and the
// unit tests: the PE and CodeView identity reader, the loader-list walk and the stack walker. Windows only. Not
// included by any shared call site.

#if !defined(_WIN32)
#error "CrashInternal.hpp is Windows only"
#endif

#include <windows.h>

#include <cstddef>
#include <cstdint>

#include "CrashCore.hpp"

namespace Luminary::crash::detail
{

// --- module identity -------------------------------------------------------------------------------

// Reads the PE header and CodeView RSDS record from a mapped image, under __try. `file_name` (may be
// null) supplies the image file name when the caller already knows it. Returns false if `base` is not
// a readable PE image.
bool read_module_identity(void *base, const char *file_name, ModuleIdentity &out) noexcept;

// The module holding `addr`, from the loader's in-memory-order list read without its lock, under __try: at most
// 1024 entries, each one's size taken from its PE header through read_module_identity. On a hit `out` holds the
// identity and the image file name as ASCII (a character above 127 becomes '?'). Calls no loader function.
bool module_by_peb_walk(uint64_t addr, ModuleIdentity &out) noexcept;

// --- walker ----------------------------------------------------------------------------------------

// Walks from `ctx` with RtlLookupFunctionEntry / RtlVirtualUnwind, the stack pointer bounded by [stack_low,
// stack_high), stopping when it does not grow (on ARM64, when it shrinks, or neither it nor Pc moves) or a frame has
// no function entry. Writes return addresses into `out`, returns the count and the stop reason.
size_t walk_stack(const CONTEXT &ctx, uint64_t stack_low, uint64_t stack_high, uint64_t *out, size_t cap,
                  WalkStop &stop) noexcept;

} // namespace Luminary::crash::detail
