///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
// The pure parts of the crash report, the same on every platform: the module table's search, the signature, the
// crash ID, the dropping of a handler-captured stack's leading frames, the allocation-free formatter and the copy
// of an exception's text. All operate on static or caller-owned memory, take no lock, allocate nothing and call no
// platform function, so they are safe on the crash path and testable off it.

#include "CrashCore.hpp"

namespace Luminary::crash::detail
{

namespace
{

const char *action_name(uint16_t a) noexcept
{
    static const char *names[] = {"Paste",  "Copy",    "Mirror",      "Move",       "Rotate",     "Scale",
                                  "Delete", "AddPart", "LoadProject", "Split",      "Cut",        "Arrange",
                                  "Undo",   "Redo",    "EditOther",   "PrintApply", "SliceStart", "Cancel"};
    return a < (sizeof(names) / sizeof(names[0])) ? names[a] : "?";
}

} // namespace

const char *exception_name(uint32_t code) noexcept
{
    switch (code)
    {
    case 0xC0000005:
        return "access violation";
    case 0xC0000006:
        return "in-page error";
    case 0xC0000374:
        return "heap corruption";
    case 0xC0000409:
        return "stack buffer overrun";
    case 0xC00000FD:
        return "stack overflow";
    case 0xC000001D:
        return "illegal instruction";
    case 0xC0000094:
        return "integer divide by zero";
    case 0xC0000096:
        return "privileged instruction";
    case 0xE06D7363:
        return "C++ exception";
    case 0xE0000101:
        return "abort / std::terminate";
    case 0xE0000102:
        return "pure virtual call";
    case 0xE0000103:
        return "invalid CRT parameter";
    default:
        return "";
    }
}

namespace
{

const char *access_kind_name(uint64_t k) noexcept
{
    return k == 0 ? "read" : (k == 1 ? "write" : (k == 8 ? "execute" : "access"));
}

const char *walk_stop_name(WalkStop s) noexcept
{
    switch (s)
    {
    case WalkStop::Complete:
        return "complete";
    case WalkStop::RspDidNotGrow:
        return "rsp did not grow";
    case WalkStop::OutOfBounds:
        return "rsp out of bounds";
    case WalkStop::NoFunctionEntry:
        return "no function entry";
    case WalkStop::LimitReached:
        return "frame limit reached";
    }
    return "?";
}

} // namespace

const char *basename_of(const char *p) noexcept
{
    const char *b = p;
    for (const char *s = p; s && *s; ++s)
        if (*s == '\\' || *s == '/')
            b = s + 1;
    return b;
}

namespace
{

// FNV-1a 32.
void fnv(uint32_t &h, const void *data, size_t n) noexcept
{
    const uint8_t *p = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < n; ++i)
    {
        h ^= p[i];
        h *= 16777619u;
    }
}

void fnv_str(uint32_t &h, const char *s) noexcept
{
    for (; s && *s; ++s)
    {
        h ^= uint8_t(*s);
        h *= 16777619u;
    }
}

} // namespace

int find_module(const ModuleIdentity *table, size_t count, uint64_t addr) noexcept
{
    // The last entry whose base is at or below addr, then its extent
    size_t lo = 0, hi = count;
    while (lo < hi)
    {
        const size_t mid = lo + (hi - lo) / 2;
        if (table[mid].base <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return -1;
    const ModuleIdentity &m = table[lo - 1];
    return addr - m.base < m.size ? int(lo - 1) : -1;
}

uint32_t compute_signature(const CaptureState &st) noexcept
{
    uint32_t h = 2166136261u;
    if (st.fault_module >= 0 && size_t(st.fault_module) < st.module_count)
        fnv_str(h, st.modules[st.fault_module].file);
    fnv(h, &st.fault_offset, sizeof(st.fault_offset));
    // The first three frames whose module is our own.
    int taken = 0;
    for (size_t i = 0; i < st.frame_count && taken < 3; ++i)
    {
        const FrameRec &f = st.frames[i];
        if (f.module_index >= 0 && size_t(f.module_index) < st.module_count &&
            st.modules[f.module_index].base == st.own_base)
        {
            fnv(h, &f.offset, sizeof(f.offset));
            ++taken;
        }
    }
    return h;
}

namespace
{

char lower(char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
}

// Case-insensitive: `s` starts with `prefix` (whole string when `exact`).
bool name_matches(const char *s, const char *prefix, bool exact) noexcept
{
    for (; *prefix; ++s, ++prefix)
        if (lower(*s) != *prefix)
            return false;
    return !exact || *s == '\0';
}

bool is_runtime_module(const char *file) noexcept
{
    for (const ModuleName &runtime : kRuntimeModules)
        if (name_matches(file, runtime.name, runtime.exact))
            return true;
    return false;
}

} // namespace

namespace
{

// splitmix64's finalizer: a bijection of the 64-bit space.
uint64_t mix64(uint64_t z) noexcept
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

constexpr uint64_t kMask40 = (uint64_t(1) << 40) - 1;

// A bijection of the 40-bit space: odd multipliers and right xor-shifts, each taken modulo 2^40.
uint64_t mix40(uint64_t x) noexcept
{
    x &= kMask40;
    x = (x * 0x9E3779B97Full) & kMask40;
    x ^= x >> 21;
    x = (x * 0xC2B2AE3D27ull) & kMask40;
    x ^= x >> 19;
    return x;
}

} // namespace

void make_crash_id(uint64_t seed, uint64_t tick, uint32_t pid, uint32_t tid, char out[10]) noexcept
{
    // The seed, PID and thread pick a starting point; the tick steps through the 40-bit space with an odd
    // stride, so distinct ticks stay distinct, and the bijective mix spreads neighbouring ticks apart.
    const uint64_t start = mix64(seed ^ mix64((uint64_t(pid) << 32) | tid));
    const uint64_t v = mix40(start + tick * 0x5DEECE66Dull);
    int o = 0;
    for (int i = 0; i < 8; ++i)
    {
        if (i == 4)
            out[o++] = '-';
        out[o++] = kCrashIdAlphabet[(v >> (35 - 5 * i)) & 31];
    }
    out[o] = '\0';
}

size_t count_runtime_frames(const CaptureState &st, const AddrRange *handlers, size_t n_handlers) noexcept
{
    size_t n = 0;
    for (; n < st.frame_count; ++n)
    {
        const FrameRec &f = st.frames[n];
        bool skip = false;
        for (size_t h = 0; h < n_handlers && !skip; ++h)
            skip = f.addr >= handlers[h].begin && f.addr < handlers[h].end;
        if (!skip && f.module_index >= 0 && size_t(f.module_index) < st.module_count)
            skip = is_runtime_module(st.modules[f.module_index].file);
        if (!skip)
            break;
    }
    return n < st.frame_count ? n : 0;
}

void drop_leading_frames(CaptureState &st, size_t n) noexcept
{
    if (n == 0 || n >= st.frame_count)
        return;
    for (size_t i = n; i < st.frame_count; ++i)
        st.frames[i - n] = st.frames[i];
    st.frame_count -= n;
    st.fault_addr = st.frames[0].addr;
    st.fault_module = st.frames[0].module_index;
    st.fault_offset = st.frames[0].offset;
    st.frames_skipped = uint32_t(n);
}

namespace
{

void guid_hex(Appender &ap, const uint8_t g[16]) noexcept
{
    // The registry/symbol-store spelling of a GUID: Data1 Data2 Data3 big-endian, Data4 as bytes.
    const uint32_t d1 = g[0] | (g[1] << 8) | (g[2] << 16) | (uint32_t(g[3]) << 24);
    const uint16_t d2 = uint16_t(g[4] | (g[5] << 8));
    const uint16_t d3 = uint16_t(g[6] | (g[7] << 8));
    ap.hex(d1, 8).ch('-').hex(d2, 4).ch('-').hex(d3, 4).ch('-');
    for (int k = 8; k < 16; ++k)
        ap.hex(g[k], 2);
}

void print_what(Appender &ap, const CaptureState &st, const char *what) noexcept
{
    if (what_in_module(st, what))
        ap.strn(what, kWhatMax);
    else
        ap.str("?");
}

// A decimal number zero-padded to `width` digits.
void dec_pad(Appender &ap, uint64_t v, int width) noexcept
{
    char t[20];
    int n = 0;
    do
    {
        t[n++] = char('0' + v % 10);
        v /= 10;
    } while (v);
    for (int w = n; w < width; ++w)
        ap.ch('0');
    while (n)
        ap.ch(t[--n]);
}

// An entry's time as milliseconds before the fault ("-12.345 ms"), or the raw tick when no clock was
// recorded. A tick after the fault (a writer that raced the capture) prints with "+".
void print_age(Appender &ap, const CaptureState &st, int64_t tick) noexcept
{
    if (st.qpc_freq <= 0 || st.fault_tick == 0)
    {
        ap.str("t").i(tick);
        return;
    }
    const int64_t d = st.fault_tick - tick;
    const uint64_t ud = d < 0 ? uint64_t(0) - uint64_t(d) : uint64_t(d);
    const uint64_t f = uint64_t(st.qpc_freq);
    const uint64_t us = (ud / f) * 1000000ull + (ud % f) * 1000000ull / f;
    const uint64_t frac = us % 1000;
    ap.ch(d < 0 ? '+' : '-').u(us / 1000).ch('.');
    ap.ch(char('0' + frac / 100)).ch(char('0' + frac / 10 % 10)).ch(char('0' + frac % 10));
    ap.str(" ms");
}

// A pipeline note reads "<step> started" or "<step> done": splits it into the step name and the verb.
bool split_step(const CaptureState &st, const char *what, size_t &name_len, bool &done) noexcept
{
    if (!what_in_module(st, what))
        return false;
    size_t n = 0;
    while (n < kWhatMax && what[n])
        ++n;
    if (n > 8 && std::memcmp(what + n - 8, " started", 8) == 0)
    {
        name_len = n - 8;
        done = false;
        return true;
    }
    if (n > 5 && std::memcmp(what + n - 5, " done", 5) == 0)
    {
        name_len = n - 5;
        done = true;
        return true;
    }
    return false;
}

// For a faulting thread with no scope of its own: the steps the pipeline ring shows as started and not
// done, newest first, with their bed and object. Returns how many it printed.
size_t print_running_steps(Appender &ap, const CaptureState &st) noexcept
{
    constexpr size_t kMaxRunning = 6;
    size_t printed = 0;
    for (size_t i = 0; i < st.pipeline_count && printed < kMaxRunning; ++i)
    {
        const PipelineEntry &e = st.pipeline[i];
        size_t name_len = 0;
        bool done = false;
        if (!split_step(st, e.what, name_len, done) || done)
            continue;
        // A newer note for the same step closes it (done) or was already printed (started again).
        bool newer = false;
        for (size_t j = 0; j < i && !newer; ++j)
        {
            const PipelineEntry &n = st.pipeline[j];
            size_t n_len = 0;
            bool n_done = false;
            newer = split_step(st, n.what, n_len, n_done) && n_len == name_len && n.bed == e.bed &&
                    n.object_id == e.object_id && std::memcmp(n.what, e.what, name_len) == 0;
        }
        if (newer)
            continue;
        if (printed == 0)
            ap.str("      no scope on this thread; steps running at the fault:\n");
        ap.str("        ").strn(e.what, name_len).str(" bed ").i(e.bed).str(" obj ").u(e.object_id).ch('\n');
        ++printed;
    }
    return printed;
}

} // namespace

size_t format_report(const CaptureState &st, char *out, size_t cap) noexcept
{
    // The body is formatted into the buffer less the truncation line, so that line always fits after a body that
    // filled its room
    constexpr char kTruncatedLine[] = "... report truncated\n";
    constexpr size_t kTruncatedLen = sizeof(kTruncatedLine) - 1;
    Appender ap(out, cap > kTruncatedLen ? cap - kTruncatedLen : 0);

    ap.str("preFlight crash report");
    if (st.crash_id[0])
        ap.ch(' ').str(st.crash_id);
    ap.ch('\n');
    if (st.have_utc)
    {
        ap.str("time: ");
        dec_pad(ap, st.utc[0], 4);
        ap.ch('-');
        dec_pad(ap, st.utc[1], 2);
        ap.ch('-');
        dec_pad(ap, st.utc[2], 2);
        ap.ch(' ');
        dec_pad(ap, st.utc[3], 2);
        ap.ch(':');
        dec_pad(ap, st.utc[4], 2);
        ap.ch(':');
        dec_pad(ap, st.utc[5], 2);
        ap.str(" UTC\n");
    }
    ap.str("version: ")
        .str(st.version)
        .str(" (")
        .str(st.build_id)
        .str(", ")
        .str(st.config)
        .str(", ")
        .str(st.allocator)
        .str(")\n");
    if (st.os[0])
        ap.str("os: ").str(st.os).ch('\n');
    ap.str("process: ");
    ap.str(st.kind == ProcessKind::Gui ? "gui" : (st.kind == ProcessKind::Console ? "console" : "viewer"));
    ap.str(" pid ").u(st.pid).str(" phase ").str(st.phase).str(" threads ").u(st.hw_threads).ch('\n');
    if (st.drawing)
        ap.str(kDrawingLine).ch('\n');
    if (st.foreign_thread)
        ap.str(kForeignThreadLine).ch('\n');
    ap.str("signature: ").hex(st.signature, 8).ch('\n');
    if (st.partial_stage[0])
        ap.str("capture partial at ").str(st.partial_stage).ch('\n');
    ap.ch('\n');

    // exception
    ap.str("exception: 0x").hex(st.code, 8);
    {
        // The backend's name for the code; a state that carries none (a hand-built one) gets the NT status name
        const char *nm = st.code_name[0] ? st.code_name : exception_name(st.code);
        if (nm[0])
            ap.str(" (").str(nm).ch(')');
    }
    ap.str(" on thread ").u(st.fault_tid);
    if (st.thread_name[0])
        ap.str(" '").str(st.thread_name).ch('\'');
    ap.ch('\n');
    ap.str("  at ");
    if (st.fault_module >= 0 && size_t(st.fault_module) < st.module_count)
        ap.str(st.modules[st.fault_module].file).str("+0x").hex(st.fault_offset);
    else
        ap.ptr(st.fault_addr);
    ap.ch('\n');
    if (st.has_access)
        ap.str("  ").str(access_kind_name(st.access_kind)).str(" of ").ptr(st.access_target).ch('\n');
    if (st.cpp_type[0])
        ap.str("  C++ type: ").str(st.cpp_type).ch('\n');
    if (st.cpp_what[0])
        ap.str("  what: ").str(st.cpp_what).ch('\n');
    // A caught exception's context is taken in the catch block, so its stack walk starts at the catch site
    if (st.caught)
        ap.str("  caught: the stack is the catch site, not the throw site\n");
    if (st.handled_by_guard && !st.caught)
        ap.str("  handled by the boolean guard\n");
    ap.ch('\n');

    // stack
    ap.str("stack (").u(st.frame_count).str(" frames, stop: ").str(walk_stop_name(st.walk_stop));
    if (st.frames_skipped)
        ap.str(", ").u(st.frames_skipped).str(" handler frames skipped");
    ap.str("):\n");
    for (size_t i = 0; i < st.frame_count; ++i)
    {
        const FrameRec &f = st.frames[i];
        ap.str("  #").u(i).ch(' ');
        if (f.module_index >= 0 && size_t(f.module_index) < st.module_count)
            ap.str(st.modules[f.module_index].file).str("+0x").hex(f.offset);
        else
            ap.ptr(f.addr);
        ap.ch('\n');
    }
    ap.ch('\n');

    // modules, with a per-section budget: module 0 (preFlight's own) and every module a printed frame or the fault
    // names. A module only a dropped handler or runtime frame named is left out.
    constexpr size_t kModulesShown = 40;
    const size_t module_count = st.module_count < kMaxModules ? st.module_count : kMaxModules;
    bool referenced[kMaxModules] = {};
    if (module_count > 0)
        referenced[0] = true;
    for (size_t i = 0; i < st.frame_count; ++i)
        if (st.frames[i].module_index >= 0 && size_t(st.frames[i].module_index) < module_count)
            referenced[st.frames[i].module_index] = true;
    if (st.fault_module >= 0 && size_t(st.fault_module) < module_count)
        referenced[st.fault_module] = true;
    ap.str("modules:\n");
    size_t modules_printed = 0;
    size_t modules_more = 0;
    for (size_t i = 0; i < module_count; ++i)
    {
        if (!referenced[i])
            continue;
        if (modules_printed == kModulesShown)
        {
            ++modules_more;
            continue;
        }
        const ModuleIdentity &m = st.modules[i];
        ap.str("  ").str(m.file[0] ? m.file : "?");
        // The identity the symbols are found by: a Windows image's PDB, or an ELF object's build ID
        if (m.have_rsds)
        {
            ap.str("  pdb ").str(m.pdb).str(" ");
            guid_hex(ap, m.guid);
            ap.str(" age ").u(m.age);
        }
        else if (m.build_id_len)
        {
            ap.str("  build-id ");
            for (size_t k = 0; k < m.build_id_len && k < sizeof(m.build_id); ++k)
                ap.hex(m.build_id[k], 2);
        }
        ap.ch('\n');
        ++modules_printed;
    }
    if (modules_more)
        ap.str("  ... ").u(modules_more).str(" more\n");
    ap.ch('\n');

    // threads, with a per-section budget; the faulting thread is always printed first
    constexpr size_t kThreadsShown = 40;
    auto print_thread = [&](const ThreadRec &t)
    {
        ap.str(t.is_fault ? "  * thread " : "    thread ").u(t.tid);
        if (t.name[0])
            ap.str(" '").str(t.name).ch('\'');
        if (t.is_fault)
            ap.str(" (faulting)");
        ap.ch('\n');
        if (t.torn)
            ap.str("      (activity being written, skipped)\n");
        else if (t.scope_count == 0)
        {
            // A worker running another thread's step (a stolen layer task) has no scope of its own: name
            // the steps the pipeline shows running instead.
            if (!t.is_fault || print_running_steps(ap, st) == 0)
                ap.str("      (no active scope)\n");
        }
        else
        {
            for (uint32_t k = 0; k < t.scope_count; ++k)
            {
                ap.str(k == 0 ? "      innermost scope: " : "      scope: ");
                print_what(ap, st, t.scopes[k].what);
                ap.str(" bed ").i(t.scopes[k].bed).str(" obj ").u(t.scopes[k].object_id).ch('\n');
            }
            if (t.total_depth > t.scope_count)
                ap.str("      ... ").u(t.total_depth - t.scope_count).str(" deeper\n");
        }
    };
    ap.str("threads:\n");
    size_t shown = 0;
    for (size_t i = 0; i < st.thread_count; ++i)
        if (st.threads[i].is_fault)
        {
            print_thread(st.threads[i]);
            ++shown;
            break;
        }
    for (size_t i = 0; i < st.thread_count && shown < kThreadsShown; ++i)
        if (!st.threads[i].is_fault)
        {
            print_thread(st.threads[i]);
            ++shown;
        }
    if (st.thread_count > shown)
        ap.str("    ... ").u(st.thread_count - shown).str(" more\n");
    ap.ch('\n');

    // user actions, newest first, timed before the fault
    ap.str("user actions:\n");
    for (size_t i = 0; i < st.action_count; ++i)
    {
        const ActionEntry &e = st.actions[i];
        ap.str("  ");
        print_age(ap, st, e.tick);
        ap.ch(' ').str(action_name(e.action));
        // PrintApply and SliceStart print their bed. A setting edit prints its numbers only, which the triage resolves
        // to the key with the console's definitions.
        SettingEdit edit;
        if (e.action == uint16_t(Action::PrintApply) || e.action == uint16_t(Action::SliceStart))
            ap.str(" bed ").i(e.a);
        else if (e.action == uint16_t(Action::EditOther) && decode_setting_edit(e.a, edit))
            ap.str(" setting ")
                .u(edit.ordinal)
                .str(" scope ")
                .u(uint8_t(edit.scope))
                .str(" count ")
                .u(edit.count)
                .str(" defs ")
                .hex(edit.keys_hash, 4);
        else if (e.a)
            ap.str(" a=").i(e.a);
        ap.ch('\n');
    }
    ap.ch('\n');

    // pipeline: the newest 32 of the captured window (the whole window feeds the running-steps list)
    constexpr size_t kPipelineShown = 32;
    const size_t pipeline_shown = st.pipeline_count < kPipelineShown ? st.pipeline_count : kPipelineShown;
    ap.str("pipeline (last ").u(pipeline_shown).str("):\n");
    for (size_t i = 0; i < pipeline_shown; ++i)
    {
        const PipelineEntry &e = st.pipeline[i];
        ap.str("  ");
        print_age(ap, st, e.tick);
        ap.ch(' ');
        print_what(ap, st, e.what);
        ap.str(" bed ").i(e.bed).str(" obj ").u(e.object_id);
        if (e.a)
            ap.str(" a=").i(e.a);
        ap.ch('\n');
    }
    ap.ch('\n');

    // settings
    ap.str("settings: ");
    if (st.settings_overflowed)
        ap.str("too large to capture");
    else if (st.settings_complete)
        ap.str("complete, slice t").i(st.settings_slice_time);
    else
        ap.str("not captured");
    ap.ch('\n');

    // crash-path counters
    ap.str("crash-path counters: losers ")
        .u(st.c_losers)
        .str(" torn ")
        .u(st.c_torn)
        .str(" slots_full ")
        .u(st.c_slots_full)
        .str(" filter_replaced ")
        .u(st.c_filter_replaced)
        .str(" module_fallback ")
        .u(st.c_module_fallback)
        .str(" module_unknown ")
        .u(st.c_module_unknown)
        .ch('\n');

    if (!ap.overflow())
        return ap.len();
    if (cap <= kTruncatedLen)
    {
        if (cap > 0)
            out[0] = '\0';
        return 0;
    }
    // A report the buffer cannot hold keeps its whole lines and ends with the truncation line, in the room kept for it
    size_t len = ap.len();
    while (len > 0 && out[len - 1] != '\n')
        --len;
    Appender tail(out + len, cap - len);
    tail.str(kTruncatedLine);
    return len + tail.len();
}

namespace
{

// A character that separates the tokens of an exception's text: white space, a control character, a quote, a
// bracket or one of , ; =
bool text_delimiter(unsigned char c) noexcept
{
    if (c <= ' ' || c == 0x7F)
        return true;
    switch (c)
    {
    case '"':
    case '\'':
    case '`':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '<':
    case '>':
    case ',':
    case ';':
    case '=':
        return true;
    default:
        return false;
    }
}

bool ascii_alpha(unsigned char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool ascii_alnum(unsigned char c) noexcept
{
    return ascii_alpha(c) || (c >= '0' && c <= '9');
}

// One token without delimiters: a drive, UNC or absolute path, anything with a backslash, or a model or G-code
// file name (the extension followed by the token's end or a character that is not a letter or digit).
bool path_token(const char *t, size_t n) noexcept
{
    if (n >= 3 && ascii_alpha((unsigned char) t[0]) && t[1] == ':' && (t[2] == '\\' || t[2] == '/'))
        return true;
    if (n >= 2 && (t[0] == '/' || t[0] == '\\'))
        return true;
    static const char *const kExtensions[] = {"3mf", "stl", "obj", "step", "stp", "amf", "gcode", "bgcode"};
    for (size_t k = 0; k < n; ++k)
    {
        if (t[k] == '\\')
            return true;
        if (t[k] != '.')
            continue;
        for (const char *ext : kExtensions)
        {
            size_t m = 0;
            while (ext[m] && k + 1 + m < n && (t[k + 1 + m] | 0x20) == ext[m])
                ++m;
            if (!ext[m] && (k + 1 + m == n || !ascii_alnum((unsigned char) t[k + 1 + m])))
                return true;
        }
    }
    return false;
}

// A span (a quoted one may hold delimiters) holds a path when any of its tokens does
bool path_span(const char *s, size_t n) noexcept
{
    size_t k = 0;
    while (k < n)
    {
        while (k < n && text_delimiter((unsigned char) s[k]))
            ++k;
        const size_t start = k;
        while (k < n && !text_delimiter((unsigned char) s[k]))
            ++k;
        if (k > start && path_token(s + start, k - start))
            return true;
    }
    return false;
}

} // namespace

size_t copy_exception_text(char *out, size_t cap, const char *src) noexcept
{
    if (cap == 0)
        return 0;
    size_t o = 0;
    bool truncated = false;
    size_t i = 0;
    while (src && src[i] && !truncated)
    {
        const unsigned char c = (unsigned char) src[i];
        if (text_delimiter(c))
        {
            if (o + 1 >= cap)
            {
                truncated = true;
                break;
            }
            out[o++] = (c < ' ' || c == 0x7F) ? ' ' : char(c);
            ++i;
            continue;
        }
        // A token runs to the next delimiter; one opened by a quote runs to the same quote, so a quoted path with
        // spaces is replaced whole
        const char prev = i > 0 ? src[i - 1] : '\0';
        const char quote = (prev == '"' || prev == '\'' || prev == '`') ? prev : '\0';
        size_t e = i;
        if (quote)
            while (src[e] && src[e] != quote)
                ++e;
        else
            while (src[e] && !text_delimiter((unsigned char) src[e]))
                ++e;
        if (path_span(src + i, e - i))
        {
            static const char kPath[] = "<path>";
            if (o + sizeof(kPath) > cap) // the replacement and the terminator, or nothing of it
            {
                truncated = true;
                break;
            }
            for (size_t k = 0; kPath[k]; ++k)
                out[o++] = kPath[k];
        }
        else
            for (size_t k = i; k < e; ++k)
            {
                if (o + 1 >= cap)
                {
                    truncated = true;
                    break;
                }
                const unsigned char t = (unsigned char) src[k];
                out[o++] = (t < ' ' || t == 0x7F) ? ' ' : char(t);
            }
        i = e;
    }
    // A cut inside a UTF-8 sequence drops the sequence's leading bytes
    if (truncated && o > 0)
    {
        size_t lead = o;
        while (lead > 0 && ((unsigned char) out[lead - 1] & 0xC0) == 0x80)
            --lead;
        if (lead > 0 && ((unsigned char) out[lead - 1] & 0xC0) == 0xC0)
        {
            const unsigned char b = (unsigned char) out[lead - 1];
            const size_t need = (b & 0xE0) == 0xC0 ? 2 : ((b & 0xF0) == 0xE0 ? 3 : 4);
            if (o - (lead - 1) < need)
                o = lead - 1;
        }
    }
    out[o] = '\0';
    return o;
}

} // namespace Luminary::crash::detail
