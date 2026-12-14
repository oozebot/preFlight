///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The macOS parts of the crash report's capture: the stack stage's walk (the fault's program counter from the saved
// registers, then backtrace()'s entries below the signal trampoline), the catch-site capture of a caught C++
// exception, and the module table read from dyld's image list with each image's extent and LC_UUID. The walk and the
// identity readers take no lock and allocate nothing; the module table's refresh takes dyld's lock and runs off the
// crash path.

#if defined(__APPLE__) && defined(PREFLIGHT_CRASH_REPORT)

#include "CrashInternalMac.hpp"
#include "CrashState.hpp"

#include <execinfo.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/dyld_images.h>
#include <mach/mach.h>
#include <stdlib.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace Luminary::crash::detail
{

namespace
{

// Trace entries taken in the handler: the handler's own frames and the signal trampoline sit above the fault's.
constexpr size_t kTraceCap = kMaxFrames + 32;

// capture_caught's own frame and the core's out-of-line caller of it lead its trace.
constexpr int kCaughtOwnFrames = 2;

// The image that holds the signal trampoline (_sigtramp), through which the kernel calls the handler.
constexpr char kTrampolineModule[] = "libsystem_platform.dylib";

uint64_t context_pc(const ucontext_t &uc, uint64_t fallback) noexcept
{
    if (!uc.uc_mcontext)
        return fallback;
#if defined(__arm64__)
    return uint64_t(uc.uc_mcontext->__ss.__pc);
#elif defined(__x86_64__)
    return uint64_t(uc.uc_mcontext->__ss.__rip);
#else
    return fallback;
#endif
}

// The extent of kTrampolineModule, recorded by the first refresh that names it, which runs before the handlers are
// installed, and fixed from then on: the image is part of the C library and never unloaded. 0 while unknown.
std::atomic<uint64_t> g_trampoline_begin{0};
std::atomic<uint64_t> g_trampoline_end{0};

// The load commands after a 64-bit Mach-O header: `at` the next one, `left` the bytes from it to the end of the
// commands, `remaining` the commands not yet read; `malformed` once a command did not fit.
struct LoadCommands
{
    const uint8_t *at = nullptr;
    size_t left = 0;
    uint32_t remaining = 0;
    bool malformed = false;
};

// False when the `size` bytes at `header` do not hold a mach_header_64 in this byte order and all its load commands.
bool open_commands(const uint8_t *header, size_t size, LoadCommands &c) noexcept
{
    mach_header_64 mh;
    if (!header || size < sizeof(mh))
        return false;
    std::memcpy(&mh, header, sizeof(mh));
    if (mh.magic != MH_MAGIC_64 || mh.sizeofcmds > size - sizeof(mh))
        return false;
    c.at = header + sizeof(mh);
    c.left = mh.sizeofcmds;
    c.remaining = mh.ncmds;
    c.malformed = false;
    return true;
}

// The next command's header into `lc`, `cmd` at its first byte. False after the last one, and on a command shorter
// than its own header or longer than what is left, which marks the commands malformed.
bool next_command(LoadCommands &c, load_command &lc, const uint8_t *&cmd) noexcept
{
    if (c.remaining == 0)
        return false;
    if (c.left < sizeof(lc))
    {
        c.malformed = true;
        return false;
    }
    std::memcpy(&lc, c.at, sizeof(lc));
    if (lc.cmdsize < sizeof(lc) || lc.cmdsize > c.left)
    {
        c.malformed = true;
        return false;
    }
    cmd = c.at;
    c.at += lc.cmdsize;
    c.left -= lc.cmdsize;
    --c.remaining;
    return true;
}

// The next LC_SEGMENT_64 into `seg`; one shorter than segment_command_64 is passed over.
bool next_segment(LoadCommands &c, segment_command_64 &seg) noexcept
{
    load_command lc;
    const uint8_t *cmd = nullptr;
    while (next_command(c, lc, cmd))
    {
        if (lc.cmd != LC_SEGMENT_64 || lc.cmdsize < sizeof(seg))
            continue;
        std::memcpy(&seg, cmd, sizeof(seg));
        return true;
    }
    return false;
}

// A segment that maps memory: a size, an initial protection, and an end that does not wrap.
bool maps_memory(const segment_command_64 &seg) noexcept
{
    return seg.vmsize > 0 && seg.initprot != VM_PROT_NONE && seg.vmsize <= UINT64_MAX - seg.vmaddr;
}

bool is_text(const segment_command_64 &seg) noexcept
{
    return std::strncmp(seg.segname, SEG_TEXT, sizeof(seg.segname)) == 0;
}

// The program's file name, read at the first refresh: the executable's path with every symbolic link resolved, so it
// names the file and not a link to it. Written and read only under g_module_refreshing.
char g_exe_file[sizeof(ModuleIdentity::file)] = {};
bool g_exe_file_read = false;

void read_exe_file(char *out, size_t cap) noexcept
{
    char path[PATH_MAX];
    char resolved[PATH_MAX];
    uint32_t size = sizeof(path);
    const char *name = ::getprogname(); // argv[0]'s file name when the path cannot be read
    if (::_NSGetExecutablePath(path, &size) == 0)
        name = basename_of(::realpath(path, resolved) ? resolved : path);
    copy_str(out, cap, name);
}

struct RefreshState
{
    ModuleIdentity *entries = nullptr;
    size_t count = 0;
    bool full = false;
};

// Image `i` of dyld's list into the table. False when the list ends here (an image unloaded since the count) or the
// table is full; true otherwise, also when the image is left out.
bool add_image(uint32_t i, RefreshState &r) noexcept
{
    if (r.count >= kModuleTableCap)
    {
        r.full = true; // the table holds the first by load order
        return false;
    }
    // dyld's list may change while it is read: a header of null ends it sooner than the count said
    const mach_header *header = ::_dyld_get_image_header(i);
    if (!header)
    {
        bump(g_c_module_list_changed);
        return false;
    }
    const char *name = ::_dyld_get_image_name(i);
    const intptr_t slide = ::_dyld_get_image_vmaddr_slide(i);
    // An unload between the reads moves the next image to index i, whose name and slide are not this header's
    if (::_dyld_get_image_header(i) != header)
    {
        bump(g_c_module_list_changed);
        return true;
    }
    if (header->filetype == MH_EXECUTE && g_exe_file[0])
        name = g_exe_file;
    else if (!name || !name[0])
        name = "unnamed";
    ModuleIdentity &m = r.entries[r.count];
    m = ModuleIdentity{};
    if (image_identity(header, slide, name, m))
        ++r.count;
    return true;
}

// dyld itself, which its own image list leaves out: its header from the task's image information, the record a
// debugger reads. Skipped when the list named it already.
void add_dyld(RefreshState &r) noexcept
{
    if (r.count >= kModuleTableCap)
    {
        r.full = true;
        return;
    }
    task_dyld_info_data_t info{};
    mach_msg_type_number_t n = TASK_DYLD_INFO_COUNT;
    if (::task_info(::mach_task_self(), TASK_DYLD_INFO, reinterpret_cast<task_info_t>(&info), &n) != KERN_SUCCESS)
        return;
    const auto *all = reinterpret_cast<const dyld_all_image_infos *>(uintptr_t(info.all_image_info_addr));
    if (!all || all->version < 2 || !all->dyldImageLoadAddress)
        return;
    const mach_header *header = all->dyldImageLoadAddress;
    const uint8_t *bytes = reinterpret_cast<const uint8_t *>(header);
    uint64_t vmaddr = 0;
    uint64_t vmsize = 0;
    if (!image_extent(bytes, sizeof(mach_header_64) + size_t(header->sizeofcmds), vmaddr, vmsize))
        return;
    for (size_t k = 0; k < r.count; ++k)
        if (r.entries[k].base == uint64_t(uintptr_t(header)))
            return;
    // The header lies at the start of __TEXT, so the slide is the header's address less that segment's
    const intptr_t slide = intptr_t(uint64_t(uintptr_t(header)) - vmaddr);
    ModuleIdentity &m = r.entries[r.count];
    m = ModuleIdentity{};
    if (image_identity(header, slide, "dyld", m))
        ++r.count;
}

void note_trampoline(const RefreshState &r) noexcept
{
    if (g_trampoline_end.load(std::memory_order_relaxed) != 0)
        return;
    for (size_t k = 0; k < r.count; ++k)
    {
        const ModuleIdentity &m = r.entries[k];
        if (std::strcmp(m.file, kTrampolineModule) != 0)
            continue;
        g_trampoline_begin.store(m.base, std::memory_order_relaxed);
        g_trampoline_end.store(m.base + m.size, std::memory_order_release);
        return;
    }
}

} // namespace

size_t frames_below_trampoline(uint64_t pc, void *const *trace, size_t trace_count, bool trace_full,
                               uint64_t tramp_begin, uint64_t tramp_end, uint64_t *out, size_t cap,
                               WalkStop &stop) noexcept
{
    stop = WalkStop::Complete;
    if (cap == 0)
    {
        stop = WalkStop::LimitReached;
        return 0;
    }
    out[0] = pc;
    size_t i = 0;
    while (i < trace_count)
    {
        const uint64_t a = reinterpret_cast<uintptr_t>(trace[i]);
        if (a >= tramp_begin && a < tramp_end)
            break;
        ++i;
    }
    if (i == trace_count)
    {
        // The trace never crossed the trampoline into the interrupted frames, so every entry is the handler's: the
        // stack is frame #0 alone.
        stop = trace_full ? WalkStop::LimitReached : WalkStop::NoFunctionEntry;
        return 1;
    }
    // The interrupted frames start at the faulting function's caller; an entry equal to pc is frame #0 again
    size_t k = i + 1;
#if defined(__x86_64__)
    // The kernel enters the trampoline with no caller, so its frame record's return address is null; the record after
    // it is the interrupted function's
    if (k < trace_count && trace[k] == nullptr)
        ++k;
#endif
    if (k < trace_count && reinterpret_cast<uintptr_t>(trace[k]) == pc)
        ++k;
    size_t n = 1;
    for (; k < trace_count; ++k)
    {
        if (n >= cap)
        {
            stop = WalkStop::LimitReached;
            return n;
        }
        out[n++] = reinterpret_cast<uintptr_t>(trace[k]);
    }
    if (trace_full)
        stop = WalkStop::LimitReached;
    else if (n == 1)
        stop = WalkStop::NoFunctionEntry; // the walk found no frame record past the trampoline
    return n;
}

bool warm_unwinder() noexcept
{
    void *trace[4];
    return ::backtrace(trace, 4) > 0;
}

bool read_uuid(const uint8_t *header, size_t size, uint8_t out[16]) noexcept
{
    LoadCommands c;
    if (!open_commands(header, size, c))
        return false;
    load_command lc;
    const uint8_t *cmd = nullptr;
    while (next_command(c, lc, cmd))
    {
        if (lc.cmd != LC_UUID || lc.cmdsize < sizeof(uuid_command))
            continue;
        uuid_command uc;
        std::memcpy(&uc, cmd, sizeof(uc));
        std::memcpy(out, uc.uuid, sizeof(uc.uuid));
        return true;
    }
    return false;
}

bool image_extent(const uint8_t *header, size_t size, uint64_t &vmaddr, uint64_t &vmsize) noexcept
{
    LoadCommands c;
    if (!open_commands(header, size, c))
        return false;
    // The start: __TEXT, else the lowest segment that maps memory
    bool have_text = false;
    bool have_any = false;
    uint64_t lo = 0;
    uint64_t hi = 0;
    segment_command_64 seg;
    while (next_segment(c, seg))
    {
        if (!maps_memory(seg) || have_text)
            continue;
        if (is_text(seg) || !have_any || seg.vmaddr < lo)
        {
            lo = seg.vmaddr;
            hi = seg.vmaddr + seg.vmsize;
            have_text = is_text(seg);
            have_any = true;
        }
    }
    if (c.malformed || !have_any)
        return false;
    // Each pass adds the segments that start where the extent ends, so the segments may be listed in any order
    for (bool grew = true; grew;)
    {
        grew = false;
        open_commands(header, size, c);
        while (next_segment(c, seg))
        {
            if (maps_memory(seg) && seg.vmaddr == hi)
            {
                hi += seg.vmsize;
                grew = true;
            }
        }
    }
    vmaddr = lo;
    vmsize = hi - lo;
    return true;
}

bool image_identity(const mach_header *header, intptr_t slide, const char *name, ModuleIdentity &out) noexcept
{
    if (!header)
        return false;
    const uint8_t *bytes = reinterpret_cast<const uint8_t *>(header);
    const size_t size = sizeof(mach_header_64) + size_t(header->sizeofcmds);
    uint64_t vmaddr = 0;
    uint64_t vmsize = 0;
    if (!image_extent(bytes, size, vmaddr, vmsize))
        return false;
    out.base = vmaddr + uint64_t(slide);
    out.size = vmsize;
    if (name)
        copy_str(out.file, sizeof(out.file), basename_of(name));
    out.build_id_len = read_uuid(bytes, size, out.build_id) ? 16 : 0;
    return true;
}

// Off the crash path only (dyld's calls take its lock): the loaded images in load order, the first kModuleTableCap of
// them, each with its extent, file name and LC_UUID, then dyld itself, sorted by base into the inactive buffer, which
// then becomes the active one. A refresh that finds another one running skips.
void refresh_module_table() noexcept
{
    if (g_module_refreshing.exchange(true, std::memory_order_acq_rel))
    {
        bump(g_c_module_refresh_skipped);
        return;
    }
    if (!g_exe_file_read)
    {
        read_exe_file(g_exe_file, sizeof(g_exe_file));
        g_exe_file_read = true;
    }

    const uint32_t idx = g_module_table_active.load(std::memory_order_acquire) == 0 ? 1u : 0u;
    ModuleTableBuf &b = g_module_table[idx];
    b.seq.fetch_add(1, std::memory_order_release); // -> odd
    std::atomic_thread_fence(std::memory_order_release);
    RefreshState r;
    r.entries = b.entries;
    const uint32_t images = ::_dyld_image_count();
    for (uint32_t i = 0; i < images; ++i)
        if (!add_image(i, r))
            break;
    if (!r.full)
        add_dyld(r);
    if (r.full)
        bump(g_c_module_table_full);
    note_trampoline(r);
    std::sort(b.entries, b.entries + r.count,
              [](const ModuleIdentity &x, const ModuleIdentity &y) { return x.base < y.base; });
    b.count.store(uint32_t(r.count), std::memory_order_release);
    b.seq.fetch_add(1, std::memory_order_release); // -> even
    // A refresh that named no image keeps the previous table
    if (r.count > 0)
        g_module_table_active.store(idx, std::memory_order_release);
    else
        bump(g_c_module_refresh_failed);
    g_module_refreshing.store(false, std::memory_order_release);
}

// The stack stage's walk. A signal's frame #0 is the program counter from its saved registers, never a return
// address; the frames below it come from backtrace(), a walk of the frame records that takes no lock, warmed at
// install. The handler runs on the alternate stack, and the walk crosses the signal trampoline into the interrupted
// frames, so the entries up to the trampoline are the handler's and are cut off. A catch-site capture's frames were
// taken by capture_caught and are copied as they are. No allocation, no lock, no stdio, no thread-local.
size_t walk_fault_stack(const FaultSource &src, uint64_t *out, size_t cap, WalkStop &stop) noexcept
{
    stop = WalkStop::Complete;
    const FaultContext *ctx = static_cast<const FaultContext *>(src.context);
    if (ctx && !ctx->uc)
    {
        size_t n = 0;
        for (; n < ctx->frame_count && n < cap; ++n)
            out[n] = ctx->frames[n];
        if (n < ctx->frame_count || ctx->frames_truncated)
            stop = WalkStop::LimitReached;
        // The report counts capture_caught's own frames as skipped handler frames
        g_capture.frames_skipped = ctx->frames_dropped;
        return n;
    }
    // Without saved registers the stack is the fault address alone
    if (!ctx)
    {
        stop = WalkStop::NoFunctionEntry;
        if (cap == 0)
            return 0;
        out[0] = src.fault_addr;
        return 1;
    }
    const uint64_t pc = context_pc(*ctx->uc, src.fault_addr);
    const uint64_t tramp_end = g_trampoline_end.load(std::memory_order_acquire);
    const uint64_t tramp_begin = g_trampoline_begin.load(std::memory_order_relaxed);
    if (tramp_end == 0)
        bump(g_c_trampoline_unknown);
    void *trace[kTraceCap];
    const int got = ::backtrace(trace, int(kTraceCap));
    const size_t count = got > 0 ? size_t(got) : 0;
    return frames_below_trampoline(pc, trace, count, count == kTraceCap, tramp_begin, tramp_end, out, cap, stop);
}

// The module table is the only list of images the crash path reads (dyld's calls take its lock): an address the
// table lacks stays unnamed.
bool module_from_loader(uint64_t, ModuleIdentity &) noexcept
{
    return false;
}

// No out-of-process dump reads a fault record of this process.
uint64_t exception_pointers_address() noexcept
{
    return 0;
}

// A C++ exception a catch block hands over, its stack taken here with backtrace(). Not inlined, and called only by
// the core's report_cpp_exception_and_end and report_cpp_exception_guarded, which are out of line too: the trace's
// entry 0 is this function and entry 1 that caller, so both are dropped and the stack starts at the catch site. The
// buffers are local, so two catching threads never share one. True when this thread took the capture.
__attribute__((noinline)) bool capture_caught(bool is_guard, const char *type, const char *what) noexcept
{
    void *trace[kMaxFrames + kCaughtOwnFrames];
    const int got = ::backtrace(trace, int(sizeof(trace) / sizeof(trace[0])));
    uint64_t frames[kMaxFrames];
    size_t n = 0;
    for (int k = kCaughtOwnFrames; k < got && n < kMaxFrames; ++k)
        frames[n++] = reinterpret_cast<uintptr_t>(trace[k]);
    FaultContext ctx;
    ctx.frames = frames;
    ctx.frame_count = n;
    ctx.frames_dropped = n > 0 ? uint32_t(kCaughtOwnFrames) : 0u;
    ctx.frames_truncated = got == int(sizeof(trace) / sizeof(trace[0]));
    CaughtException caught;
    caught.type = type;
    caught.what = what;
    handle_caught_exception(ctx, is_guard, caught);
    return caught.captured;
}

} // namespace Luminary::crash::detail

#endif // __APPLE__ && PREFLIGHT_CRASH_REPORT
