///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The Linux parts of the crash report's capture: the stack stage's walk (the fault's program counter from the saved
// registers, then the unwinder's trace below it), the catch-site capture of a caught C++ exception, and the module
// table read through dl_iterate_phdr with each object's extent and GNU build ID. The walk and the identity readers
// take no lock and allocate nothing; the module table's refresh takes the loader's lock and runs off the crash path.

#if defined(__linux__)

#include "CrashInternalLinux.hpp"
#include "CrashState.hpp"

#include <dlfcn.h>
#include <elf.h>
#include <execinfo.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace Luminary::crash::detail
{

namespace
{

// Trace entries taken in the handler: the handler's own frames and the signal trampoline sit above the fault's.
constexpr size_t kTraceCap = kMaxFrames + 32;

// capture_caught's own frame and the core's out-of-line caller of it lead its trace.
constexpr int kCaughtOwnFrames = 2;

constexpr uint64_t align_up(uint64_t v, uint64_t a) noexcept
{
    return (v + a - 1) & ~(a - 1);
}

uint64_t context_pc(const ucontext_t &uc, uint64_t fallback) noexcept
{
#if defined(__x86_64__)
    (void) fallback;
    return uint64_t(uc.uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
    (void) fallback;
    return uint64_t(uc.uc_mcontext.pc);
#else
    (void) uc;
    return fallback;
#endif
}

// False when the code at `pc` cannot be read. The unwinder reads the code at an address it has no unwind data for,
// to recognise the signal trampoline, so a jump to an unmapped address other than 0 would fault inside backtrace().
// process_vm_readv on this process returns EFAULT instead of faulting; any other failure (a sandbox that refuses the
// call) leaves the walk to the unwinder.
bool code_readable(uint64_t pc) noexcept
{
    if (pc == 0)
        return true; // the unwinder stops at 0 without reading it
    const int saved_errno = errno;
    uint8_t probe[9]; // the most the trampoline check reads: 9 bytes on x86-64, 8 on aarch64
    iovec local{probe, sizeof(probe)};
    iovec remote{reinterpret_cast<void *>(uintptr_t(pc)), sizeof(probe)};
    const ssize_t got = ::process_vm_readv(::getpid(), &local, 1, &remote, 1, 0);
    const bool unreadable = got < 0 && errno == EFAULT;
    errno = saved_errno;
    return !unreadable;
}

// True when a readable PT_LOAD holds the whole of `note`, so reading it cannot fault.
bool note_is_mapped(const ElfW(Phdr) * phdr, size_t phnum, const ElfW(Phdr) & note) noexcept
{
    for (size_t k = 0; k < phnum; ++k)
    {
        const ElfW(Phdr) &ph = phdr[k];
        if (ph.p_type == PT_LOAD && (ph.p_flags & PF_R) && note.p_vaddr >= ph.p_vaddr &&
            note.p_vaddr - ph.p_vaddr <= ph.p_filesz && note.p_filesz <= ph.p_filesz - (note.p_vaddr - ph.p_vaddr))
            return true;
    }
    return false;
}

// The program's file name, read from /proc/self/exe at the first refresh, since its dlpi_name is empty. Written and
// read only under g_module_refreshing.
char g_exe_file[sizeof(ModuleIdentity::file)] = {};
bool g_exe_file_read = false;

void read_exe_file(char *out, size_t cap) noexcept
{
    char path[4096];
    const ssize_t n = ::readlink("/proc/self/exe", path, sizeof(path) - 1);
    const char *name = program_invocation_short_name; // argv[0]'s file name when /proc cannot be read
    if (n > 0)
    {
        size_t len = size_t(n);
        // A program file replaced while it runs reads back with this suffix, which is not part of its name
        constexpr char kDeleted[] = " (deleted)";
        constexpr size_t kDeletedLen = sizeof(kDeleted) - 1;
        if (len > kDeletedLen && std::memcmp(path + len - kDeletedLen, kDeleted, kDeletedLen) == 0)
            len -= kDeletedLen;
        path[len] = '\0';
        name = basename_of(path);
    }
    copy_str(out, cap, name);
}

struct RefreshState
{
    ModuleIdentity *entries = nullptr;
    size_t count = 0;
    size_t seen = 0;
    bool full = false;
};

int add_object(dl_phdr_info *info, size_t, void *data) noexcept
{
    RefreshState &r = *static_cast<RefreshState *>(data);
    if (r.count >= kModuleTableCap)
    {
        r.full = true; // the table holds the first by load order
        return 1;
    }
    // The program is the first object reported, and its dlpi_name is empty
    const bool first = r.seen++ == 0;
    const char *name = info->dlpi_name;
    if (!name || !name[0])
        name = first ? g_exe_file : "unnamed";
    ModuleIdentity &m = r.entries[r.count];
    m = ModuleIdentity{};
    if (object_identity(*info, name, m))
        ++r.count;
    return 0;
}

} // namespace

size_t frames_below_pc(uint64_t pc, void *const *trace, size_t trace_count, bool trace_full, uint64_t *out, size_t cap,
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
    while (i < trace_count && reinterpret_cast<uintptr_t>(trace[i]) != pc)
        ++i;
    if (i == trace_count)
    {
        // The trace never reached the fault's frame. A call through a null function pointer lands here: the
        // unwinder stops at an address with no unwind data, so the stack is frame #0 alone.
        stop = trace_full ? WalkStop::LimitReached : WalkStop::NoFunctionEntry;
        return 1;
    }
    size_t n = 1;
    for (size_t k = i + 1; k < trace_count; ++k)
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
        stop = WalkStop::NoFunctionEntry; // the unwinder found no unwind data at the fault's address
    return n;
}

bool warm_unwinder() noexcept
{
    void *trace[4];
    ::backtrace(trace, 4);
    return ::dlsym(RTLD_DEFAULT, "_dl_find_object") != nullptr;
}

size_t read_build_id(uint64_t load_bias, const ElfW(Phdr) * phdr, size_t phnum, uint8_t *out, size_t cap) noexcept
{
    if (!phdr)
        return 0;
    for (size_t k = 0; k < phnum; ++k)
    {
        const ElfW(Phdr) &ph = phdr[k];
        if (ph.p_type != PT_NOTE || ph.p_filesz == 0 || !note_is_mapped(phdr, phnum, ph))
            continue;
        const uint64_t align = ph.p_align == 8 ? 8 : 4;
        const uint8_t *seg = reinterpret_cast<const uint8_t *>(uintptr_t(load_bias + ph.p_vaddr));
        const uint64_t size = ph.p_filesz;
        uint64_t pos = 0;
        while (size - pos >= sizeof(ElfW(Nhdr)))
        {
            ElfW(Nhdr) nh;
            std::memcpy(&nh, seg + pos, sizeof(nh));
            const uint64_t left = size - pos;
            // The descriptor follows the header and the name, and the next note the descriptor, each at the alignment
            const uint64_t desc_off = align_up(sizeof(ElfW(Nhdr)) + uint64_t(nh.n_namesz), align);
            if (desc_off > left || uint64_t(nh.n_descsz) > left - desc_off)
                break; // a note that runs past its segment ends that segment's walk
            if (nh.n_type == NT_GNU_BUILD_ID && nh.n_namesz == 4 &&
                std::memcmp(seg + pos + sizeof(ElfW(Nhdr)), "GNU", 4) == 0)
            {
                if (nh.n_descsz == 0 || nh.n_descsz > cap)
                    return 0;
                std::memcpy(out, seg + pos + desc_off, nh.n_descsz);
                return nh.n_descsz;
            }
            const uint64_t next = align_up(desc_off + uint64_t(nh.n_descsz), align);
            if (next > left)
                break;
            pos += next;
        }
    }
    return 0;
}

bool object_identity(const dl_phdr_info &info, const char *name, ModuleIdentity &out) noexcept
{
    uint64_t lo = UINT64_MAX;
    uint64_t hi = 0;
    for (size_t k = 0; k < size_t(info.dlpi_phnum); ++k)
    {
        const ElfW(Phdr) &ph = info.dlpi_phdr[k];
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
            continue;
        lo = std::min<uint64_t>(lo, ph.p_vaddr);
        hi = std::max<uint64_t>(hi, ph.p_vaddr + ph.p_memsz);
    }
    if (hi <= lo)
        return false;
    out.base = uint64_t(info.dlpi_addr) + lo;
    out.size = hi - lo;
    if (name)
        copy_str(out.file, sizeof(out.file), basename_of(name));
    out.build_id_len = uint8_t(read_build_id(uint64_t(info.dlpi_addr), info.dlpi_phdr, size_t(info.dlpi_phnum),
                                             out.build_id, sizeof(out.build_id)));
    return true;
}

// Off the crash path only (dl_iterate_phdr takes the loader's lock): the loaded objects in load order, the first
// kModuleTableCap of them, each with its extent, file name and build ID, sorted by base into the inactive buffer,
// which then becomes the active one. A refresh that finds another one running skips.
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
    ::dl_iterate_phdr(add_object, &r);
    if (r.full)
        bump(g_c_module_table_full);
    std::sort(b.entries, b.entries + r.count,
              [](const ModuleIdentity &x, const ModuleIdentity &y) { return x.base < y.base; });
    b.count.store(uint32_t(r.count), std::memory_order_release);
    b.seq.fetch_add(1, std::memory_order_release); // -> even
    // A refresh that named no object keeps the previous table
    if (r.count > 0)
        g_module_table_active.store(idx, std::memory_order_release);
    else
        bump(g_c_module_refresh_failed);
    g_module_refreshing.store(false, std::memory_order_release);
}

// The stack stage's walk. A signal's frame #0 is the program counter from its saved registers, never a return
// address; the frames below it come from backtrace(), warmed at install so it opens no file here. A catch-site
// capture's frames were taken by capture_caught and are copied as they are. No allocation, no lock, no stdio.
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
    if (!code_readable(pc))
    {
        bump(g_c_pc_unreadable);
        stop = WalkStop::NoFunctionEntry;
        if (cap == 0)
            return 0;
        out[0] = pc;
        return 1;
    }
    void *trace[kTraceCap];
    const int got = ::backtrace(trace, int(kTraceCap));
    const size_t count = got > 0 ? size_t(got) : 0;
    return frames_below_pc(pc, trace, count, count == kTraceCap, out, cap, stop);
}

// Linux has no list of loaded objects the crash path may read without the loader's lock: an address the module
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

#endif // __linux__
