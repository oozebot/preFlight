///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The Windows parts of the crash report's capture: the module-identity reader (the PE header and its CodeView RSDS
// record), the loader-list walk the module lookup falls back to, and the stack walker over the unwind data. All
// operate on static or caller-owned memory, take no lock, allocate nothing and call no loader function, so they are
// safe on the crash path and testable off it.

#if defined(_WIN32)

#include "CrashInternal.hpp"

#include <winternl.h> // the documented PEB, PEB_LDR_DATA and LDR_DATA_TABLE_ENTRY fields

namespace Luminary::crash::detail
{

bool read_module_identity(void *base, const char *file_name, ModuleIdentity &out) noexcept
{
    __try
    {
        const uint8_t *b = static_cast<const uint8_t *>(base);
        const IMAGE_DOS_HEADER *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(b);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;
        const IMAGE_NT_HEADERS64 *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(b + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;
        out.base = reinterpret_cast<uint64_t>(base);
        out.size = nt->OptionalHeader.SizeOfImage;

        if (file_name)
        {
            const char *f = basename_of(file_name);
            size_t i = 0;
            for (; i + 1 < sizeof(out.file) && f[i]; ++i)
                out.file[i] = f[i];
            out.file[i] = '\0';
        }

        const IMAGE_DATA_DIRECTORY &dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        if (dd.VirtualAddress && dd.Size)
        {
            const IMAGE_DEBUG_DIRECTORY *dbg = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY *>(b + dd.VirtualAddress);
            const size_t count = dd.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
            for (size_t k = 0; k < count; ++k)
            {
                if (dbg[k].Type != IMAGE_DEBUG_TYPE_CODEVIEW || dbg[k].AddressOfRawData == 0)
                    continue;
                const uint8_t *cv = b + dbg[k].AddressOfRawData;
                if (std::memcmp(cv, "RSDS", 4) != 0)
                    continue;
                std::memcpy(out.guid, cv + 4, 16);
                out.age = *reinterpret_cast<const uint32_t *>(cv + 20);
                const char *pdb = basename_of(reinterpret_cast<const char *>(cv + 24));
                size_t i = 0;
                for (; i + 1 < sizeof(out.pdb) && pdb[i]; ++i)
                    out.pdb[i] = pdb[i];
                out.pdb[i] = '\0';
                out.have_rsds = true;
                break;
            }
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

namespace
{

// The loader's list is read without its lock, so its length is bounded: a torn link cannot loop the walk.
constexpr size_t kLoaderWalkLimit = 1024;

#if defined(_WIN64)
// The fields winternl.h documents sit where the 64-bit loader writes them, on x64 and on ARM64.
static_assert(offsetof(TEB, ProcessEnvironmentBlock) == 0x60, "TEB layout");
static_assert(offsetof(PEB, Ldr) == 0x18, "PEB layout");
static_assert(offsetof(PEB_LDR_DATA, InMemoryOrderModuleList) == 0x20, "PEB_LDR_DATA layout");
static_assert(offsetof(LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks) == 0x10, "LDR_DATA_TABLE_ENTRY layout");
static_assert(offsetof(LDR_DATA_TABLE_ENTRY, DllBase) == 0x30, "LDR_DATA_TABLE_ENTRY layout");
static_assert(offsetof(LDR_DATA_TABLE_ENTRY, FullDllName) == 0x48, "LDR_DATA_TABLE_ENTRY layout");
#endif

// The file name part of a loader path, as ASCII: a character above 127 becomes '?'. No conversion API.
void copy_loader_file_name(const UNICODE_STRING &path, char *out, size_t cap) noexcept
{
    const size_t n = path.Buffer ? path.Length / sizeof(wchar_t) : 0;
    size_t start = 0;
    for (size_t i = 0; i < n; ++i)
        if (path.Buffer[i] == L'\\' || path.Buffer[i] == L'/')
            start = i + 1;
    size_t o = 0;
    for (size_t i = start; i < n && path.Buffer[i] && o + 1 < cap; ++i)
        out[o++] = path.Buffer[i] > 127 ? '?' : char(path.Buffer[i]);
    out[o] = '\0';
}

} // namespace

bool module_by_peb_walk(uint64_t addr, ModuleIdentity &out) noexcept
{
    // Plain data only in this frame, so it needs no unwinding. A torn link or a freed entry faults into the
    // __except or fails the PE checks of read_module_identity.
    __try
    {
        const PEB *peb = NtCurrentTeb()->ProcessEnvironmentBlock;
        if (!peb || !peb->Ldr)
            return false;
        const LIST_ENTRY *head = &peb->Ldr->InMemoryOrderModuleList;
        const LIST_ENTRY *link = head->Flink;
        for (size_t k = 0; k < kLoaderWalkLimit && link && link != head; ++k)
        {
            const LDR_DATA_TABLE_ENTRY *e = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
            const uint64_t base = reinterpret_cast<uint64_t>(e->DllBase);
            if (base != 0 && addr >= base)
            {
                // Each candidate starts from an empty record, so no field of an earlier one carries over
                out = ModuleIdentity{};
                if (read_module_identity(e->DllBase, nullptr, out) && addr - base < out.size)
                {
                    copy_loader_file_name(e->FullDllName, out.file, sizeof(out.file));
                    return true;
                }
            }
            link = link->Flink;
        }
        out = ModuleIdentity{};
        return false;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

#if defined(_M_ARM64)
// On ARM64 a function with no unwind data is a leaf that returns through Lr and leaves Sp as it was, and a function
// that allocates no stack unwinds to the same Sp. So a step may keep Sp, as long as it moves Pc.
size_t walk_stack(const CONTEXT &ctx_in, uint64_t stack_low, uint64_t stack_high, uint64_t *out, size_t cap,
                  WalkStop &stop) noexcept
{
    CONTEXT ctx = ctx_in;
    size_t n = 0;
    stop = WalkStop::Complete;
    bool prev_leaf = false;
    while (true)
    {
        if (n >= cap)
        {
            stop = WalkStop::LimitReached;
            break;
        }
        out[n++] = ctx.Pc;

        const uint64_t prev_sp = ctx.Sp;
        const uint64_t prev_pc = ctx.Pc;
        enum
        {
            Unwound,
            LeafReturned,
            NoEntry,
            BadSp
        } step = NoEntry;
        __try
        {
            DWORD64 image_base = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Pc, &image_base, nullptr);
            if (fn != nullptr)
            {
                PVOID handler_data = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Pc, fn, &ctx, &handler_data, &establisher, nullptr);
                step = Unwound;
            }
            else if (prev_leaf || ctx.Lr == ctx.Pc)
            {
                // Two frames in a row without unwind data is not a real stack. An ordinary unwind leaves Lr equal
                // to Pc, and then Lr has no return address of this frame's own. Either way, stop rather than scan.
                step = NoEntry;
            }
            else if ((ctx.Sp & 15) != 0 || (stack_high && (ctx.Sp < stack_low || ctx.Sp >= stack_high)))
            {
                step = BadSp;
            }
            else
            {
                // A leaf function (or a call through a bad pointer) has no unwind data and no frame of its
                // own: the return address is in Lr, and Sp is already the caller's.
                ctx.Pc = ctx.Lr;
                step = LeafReturned;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            stop = WalkStop::OutOfBounds;
            break;
        }
        if (step == NoEntry)
        {
            stop = WalkStop::NoFunctionEntry;
            break;
        }
        if (step == BadSp)
        {
            stop = WalkStop::OutOfBounds;
            break;
        }
        prev_leaf = step == LeafReturned;
        if (ctx.Pc == 0)
        {
            stop = WalkStop::Complete;
            break;
        }
        if (ctx.Sp < prev_sp || (ctx.Sp == prev_sp && ctx.Pc == prev_pc))
        {
            stop = WalkStop::RspDidNotGrow;
            break;
        }
        if (stack_high && (ctx.Sp < stack_low || ctx.Sp >= stack_high))
        {
            stop = WalkStop::OutOfBounds;
            break;
        }
    }
    return n;
}
#else
size_t walk_stack(const CONTEXT &ctx_in, uint64_t stack_low, uint64_t stack_high, uint64_t *out, size_t cap,
                  WalkStop &stop) noexcept
{
    CONTEXT ctx = ctx_in;
    size_t n = 0;
    stop = WalkStop::Complete;
    bool prev_leaf = false;
    while (true)
    {
        if (n >= cap)
        {
            stop = WalkStop::LimitReached;
            break;
        }
        out[n++] = ctx.Rip;

        const uint64_t prev_rsp = ctx.Rsp;
        enum
        {
            Unwound,
            LeafPopped,
            NoEntry,
            BadRsp
        } step = NoEntry;
        __try
        {
            DWORD64 image_base = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &image_base, nullptr);
            if (fn != nullptr)
            {
                PVOID handler_data = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Rip, fn, &ctx, &handler_data, &establisher,
                                 nullptr);
                step = Unwound;
            }
            else if (prev_leaf)
            {
                // Two frames in a row without unwind data is not a real stack: stop rather than scan.
                step = NoEntry;
            }
            else if ((ctx.Rsp & 7) != 0 || (stack_high && (ctx.Rsp < stack_low || ctx.Rsp + 8 > stack_high)))
            {
                step = BadRsp;
            }
            else
            {
                // A leaf function (or a call through a bad pointer) has no unwind data and no frame of its
                // own: the return address is at [Rsp].
                ctx.Rip = *reinterpret_cast<const DWORD64 *>(ctx.Rsp);
                ctx.Rsp += 8;
                step = LeafPopped;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            stop = WalkStop::OutOfBounds;
            break;
        }
        if (step == NoEntry)
        {
            stop = WalkStop::NoFunctionEntry;
            break;
        }
        if (step == BadRsp)
        {
            stop = WalkStop::OutOfBounds;
            break;
        }
        prev_leaf = step == LeafPopped;
        if (ctx.Rip == 0)
        {
            stop = WalkStop::Complete;
            break;
        }
        if (ctx.Rsp <= prev_rsp)
        {
            stop = WalkStop::RspDidNotGrow;
            break;
        }
        if (stack_high && (ctx.Rsp < stack_low || ctx.Rsp >= stack_high))
        {
            stop = WalkStop::OutOfBounds;
            break;
        }
    }
    return n;
}
#endif

} // namespace Luminary::crash::detail

#endif // _WIN32
