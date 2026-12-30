// Rollback runtime: undo-log frame snapshots and deterministic re-simulation. See rewind.h.
#include "rewind.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <vector>

#include <nx/runtime.h>

#include "audio_control.h"
#include "determinism.h"
#include "hid_input.h"
#include "kernel.h"
#include "platform.h"

#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__ANDROID__)
#define NX_RB_IMPL 1
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#if !defined(__ANDROID__)
#include <ucontext.h>
#endif
#else
#define NX_RB_IMPL 0
// Non-Linux/Android hosts have no ucontext/guest-page-protection rewind yet: keep netplay's lockstep boundary
// hook working (no rollback, inputs delayed by the netplay menu delay) and return safe defaults everywhere else.
namespace nx::rollback {
namespace {
BoundaryHook g_stub_hook = nullptr;
ResumeHook g_stub_resume = nullptr;
std::atomic<bool> g_stub_enabled{false};
}  // namespace
void set_boundary_hook(BoundaryHook fn) { g_stub_hook = fn; }
void set_resume_hook(ResumeHook fn) { g_stub_resume = fn; }
void set_enabled(bool on) { g_stub_enabled.store(on, std::memory_order_relaxed); }
bool enabled() { return g_stub_enabled.load(std::memory_order_relaxed); }
void on_present(CPU& c) {
    if (g_stub_hook) g_stub_hook(c, g_frame.load());
}
bool request_rollback(uint64_t, uint64_t) { return false; }
void shutdown() {}
bool in_replay() { return false; }
uint64_t replay_until() { return 0; }
bool tracking_active() { return false; }
uint64_t oldest_frame() { return 0; }
bool fault_handler(void*) { return false; }
void prepare_host_write(uint64_t, size_t) {}
void quiesce_enter() {}
void quiesce_leave() {}
void quiesce_begin() {}
void quiesce_end() {}
}  // namespace nx::rollback
#endif

#if NX_RB_IMPL

#if defined(__ANDROID__)
// Host context switch on AArch64: callee-saved GPRs, SP and FP/SIMD registers. Bionic has no getcontext/setcontext.
struct RbCtx {
    uint64_t x[12];  // x19..x30
    uint64_t sp;
    uint64_t d[8];   // d8..d15
};
extern "C" int nx_ctx_save(RbCtx*);
extern "C" void nx_ctx_restore(RbCtx*, int);
extern "C" void nx_call_on_stack(void (*)(), void*, size_t);
__asm__(R"(
.text
.p2align 2
.globl nx_ctx_save
.type nx_ctx_save,%function
nx_ctx_save:
    stp x19, x20, [x0, #0]
    stp x21, x22, [x0, #16]
    stp x23, x24, [x0, #32]
    stp x25, x26, [x0, #48]
    stp x27, x28, [x0, #64]
    stp x29, x30, [x0, #80]
    mov x1, sp
    str x1, [x0, #96]
    stp d8, d9, [x0, #104]
    stp d10, d11, [x0, #120]
    stp d12, d13, [x0, #136]
    stp d14, d15, [x0, #152]
    mov w0, #0
    ret

.p2align 2
.globl nx_ctx_restore
.type nx_ctx_restore,%function
nx_ctx_restore:
    mov x16, x0
    mov w0, w1
    ldp d8, d9, [x16, #104]
    ldp d10, d11, [x16, #120]
    ldp d12, d13, [x16, #136]
    ldp d14, d15, [x16, #152]
    ldp x19, x20, [x16, #0]
    ldp x21, x22, [x16, #16]
    ldp x23, x24, [x16, #32]
    ldp x25, x26, [x16, #48]
    ldp x27, x28, [x16, #64]
    ldp x29, x30, [x16, #80]
    ldr x17, [x16, #96]
    mov sp, x17
    ret

.p2align 2
.globl nx_call_on_stack
.type nx_call_on_stack,%function
nx_call_on_stack:
    add x1, x1, x2
    and x1, x1, #-16
    mov sp, x1
    blr x0
    brk #0
)");
using RbCtxType = RbCtx;
inline void rb_ctx_save(RbCtx& c) { nx_ctx_save(&c); }
inline uint64_t rb_ctx_sp(const RbCtx& c) { return c.sp; }
inline void rb_ctx_restore(RbCtx& c) {
    nx_ctx_restore(&c, 1);
    _exit(6);
}
#else
using RbCtxType = ucontext_t;
inline void rb_ctx_save(RbCtxType& c) { getcontext(&c); }
inline uint64_t rb_ctx_sp(const RbCtxType& c) { return static_cast<uint64_t>(c.uc_mcontext.gregs[REG_RSP]); }
inline void rb_ctx_restore(RbCtxType& c) { setcontext(&c); }
#endif

namespace nx::rollback {

namespace {

constexpr int kWindow = 12;           // frames that can be rolled back (the PC game's 12-frame cap)
constexpr size_t kPage = 4096;
constexpr uint64_t kStackMargin = 512;
constexpr int kMaxLogs = kWindow + 2;
constexpr uint32_t kLogCapacity = 12288;  // max distinct dirty pages in one frame
constexpr uint32_t kSlotCount = 49152;    // pre-image slots in the circular pool (192 MiB max)
constexpr int kMaxRanges = 64;

bool g_log = false;
std::atomic<bool> g_session_enabled{false};
bool g_inited = false;     // env parsed / things set up
bool g_tracking = false;   // active during a fight

// Sequential-write batching: the game fills large contiguous buffers (vertex/command data) every frame. Taking one
// fault per 4 KiB page costs ~1500 signals + mprotects per frame and drops the game to 30 fps or less. When the main
// thread faults consecutive pages, log and unprotect a small run ahead in one mprotect. Other threads keep the
// single-page path (their writes race with restore less predictably).
constexpr uint32_t kFaultBatch = 16;
thread_local bool t_rollback_main = false;
thread_local uint64_t t_last_fault_page = 0;
thread_local uint32_t t_fault_run = 0;

// ---- guest ranges ----------------------------------------------------------------------------------------------

struct Range {
    uint64_t start, end;  // end exclusive
    uint32_t base_index;  // first page index in the dirty bitmap
};

Range g_ranges[kMaxRanges];
std::atomic<uint32_t> g_range_count{0};
uint32_t g_total_pages = 0;
uint64_t g_excl[1024];  // lo/hi pairs excluded from rollback (other threads' stacks/TLS, RED protocol state)
int g_excl_n = 0;

inline void add_excl_pair(uint64_t lo, uint64_t hi) {
    if (g_excl_n + 2 > 1024 || hi <= lo) return;
    g_excl[g_excl_n++] = lo & ~uint64_t(0xfff);
    g_excl[g_excl_n++] = (hi + 0xfff) & ~uint64_t(0xfff);
}

// Byte ranges inside tracked pages that must never be rewound (e.g. PRUDP/NEX connection state sharing a page
// with the RED input cursor). Their current bytes are preserved when the surrounding page is restored from a log.
struct LiveRange {
    uint64_t lo, hi;
};
LiveRange g_live[64];
int g_live_n = 0;

void add_live_range(uint64_t lo, uint64_t hi) {
    if (g_live_n >= 64 || hi <= lo) return;
    g_live[g_live_n++] = {lo, hi};
}

inline bool page_excluded(uint64_t page) {
    for (int i = 0; i < g_excl_n; i += 2)
        if (page >= g_excl[i] && page < g_excl[i + 1]) return true;
    return false;
}
std::vector<uint64_t> g_dirty_bitmap;  // 1 bit per tracked page, current frame (atomics via __atomic builtins)

CPU* g_current_cpu = nullptr;
uint64_t g_stack_base = 0, g_stack_top = 0;

struct VmBlock {
    uint64_t addr, size;
    uint32_t state;
};

void collect_vm(uint64_t addr, uint64_t size, uint32_t state, void* ud) {
    if (state == kMemInaccessible || state == kMemFree || state == kMemCode) return;
    static_cast<std::vector<VmBlock>*>(ud)->push_back({addr, size, state});
}

// Rebuild the fixed signal-handler range table while tracking is off or at a frame boundary.
bool refresh_ranges() {
    std::vector<VmBlock> blocks;
    vm_foreach(collect_vm, &blocks);
    if (blocks.size() > size_t(kMaxRanges)) {
        log("rb: too many guest blocks (%zu > %d)", blocks.size(), kMaxRanges);
        return false;
    }
    uint32_t idx = 0;
    uint32_t n = 0;
    for (const VmBlock& b : blocks) {
        uint64_t start = b.addr & ~uint64_t(kPage - 1);
        uint64_t end = (b.addr + b.size + kPage - 1) & ~uint64_t(kPage - 1);
        g_ranges[n++] = {start, end, idx};
        idx += uint32_t((end - start) / kPage);
    }
    g_total_pages = idx;
    g_dirty_bitmap.assign((idx + 63) / 64, 0);
    g_range_count.store(n, std::memory_order_release);
    return true;
}

bool in_tracked_range(uint64_t addr) {
    uint32_t n = g_range_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; i++)
        if (addr >= g_ranges[i].start && addr < g_ranges[i].end) return true;
    return false;
}

bool page_index(uint64_t addr, uint32_t& out) {
    uint32_t n = g_range_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; i++)
        if (addr >= g_ranges[i].start && addr < g_ranges[i].end) {
            out = g_ranges[i].base_index + uint32_t((addr - g_ranges[i].start) / kPage);
            return true;
        }
    return false;
}

// ---- undo logs / slots ----------------------------------------------------------------------------------------

struct LogEntry {
    uint64_t addr;
    uint32_t slot;
    uint32_t _pad;
};

struct Log {
    uint64_t step_frame = 0;  // the simulation frame (input sample) whose writes this log undoes
    std::atomic<uint32_t> count{0};
    std::vector<LogEntry> entries;
};

struct Snapshot {
    uint64_t frame = 0;
    CPU cpu{};
    RbCtxType* uc = nullptr;
    uint64_t stack_low = 0;
    std::vector<uint8_t> stack;
    uint64_t virt = 0, reads = 0, rng = 0;
};

std::array<Log, kMaxLogs> g_logs;  // preallocated logs (entries resized in ensure_logs)
std::vector<int> g_free_log_ids;
std::atomic<int> g_current_log{-1};
uint8_t* g_slots = nullptr;  // kSlotCount * kPage
std::atomic<uint32_t> g_next_slot{0};
volatile sig_atomic_t g_restoring = 0;
std::atomic<bool> g_overflow{false};

std::vector<std::unique_ptr<Snapshot>> g_snap_pool;
std::vector<Snapshot*> g_free_snaps;
std::vector<std::unique_ptr<RbCtxType>> g_uc_pool;
std::vector<RbCtxType*> g_free_ucs;
std::deque<Snapshot*> g_snaps;  // S_base .. S_current, ascending
std::deque<int> g_ring_logs;    // L_base .. L_current-1, ascending (indices in g_logs)

uint32_t g_live_slots = 0;

int alloc_log() {
    if (g_free_log_ids.empty()) return -1;
    int id = g_free_log_ids.back();
    g_free_log_ids.pop_back();
    g_logs[id].count.store(0, std::memory_order_relaxed);
    g_logs[id].step_frame = 0;
    return id;
}

void free_log(int id) {
    if (id >= 0) g_free_log_ids.push_back(id);
}

void retire_log(int id) {
    if (id < 0) return;
    uint32_t n = std::min<uint32_t>(g_logs[id].count.load(std::memory_order_relaxed), kLogCapacity);
    if (g_live_slots >= n) g_live_slots -= n;
    else g_live_slots = 0;
    free_log(id);
}

void ensure_logs() {
    if (!g_logs[0].entries.empty()) return;
    for (Log& l : g_logs) l.entries.resize(kLogCapacity);
    for (int i = kMaxLogs - 1; i >= 0; i--) g_free_log_ids.push_back(i);
}

RbCtxType* get_uc() {
    if (!g_free_ucs.empty()) {
        RbCtxType* u = g_free_ucs.back();
        g_free_ucs.pop_back();
        std::memset(u, 0, sizeof(*u));
        return u;
    }
    g_uc_pool.push_back(std::make_unique<RbCtxType>());
    std::memset(g_uc_pool.back().get(), 0, sizeof(RbCtxType));
    return g_uc_pool.back().get();
}

Snapshot* alloc_snapshot() {
    Snapshot* s;
    if (!g_free_snaps.empty()) {
        s = g_free_snaps.back();
        g_free_snaps.pop_back();
    } else {
        g_snap_pool.push_back(std::make_unique<Snapshot>());
        s = g_snap_pool.back().get();
    }
    s->frame = 0;
    s->cpu = CPU{};
    s->stack_low = 0;
    s->stack.clear();
    s->virt = s->reads = s->rng = 0;
    s->uc = get_uc();
    return s;
}

void recycle_snapshot(Snapshot* s) {
    if (!s) return;
    s->frame = 0;
    s->cpu = CPU{};
    s->stack_low = 0;
    s->stack.clear();
    if (s->uc) {
        g_free_ucs.push_back(s->uc);
        s->uc = nullptr;
    }
    g_free_snaps.push_back(s);
}

bool g_boundary_active = false;
BoundaryHook g_boundary_hook = nullptr;
ResumeHook g_resume_hook = nullptr;

bool g_replay_active = false;
uint32_t g_battle_idle_frames = 0;
uint64_t g_replay_until_frame = 0;
volatile sig_atomic_t g_resuming = 0;
uint8_t* g_alt_stack = nullptr;
size_t g_alt_size = 1 << 20;
Snapshot* g_restore_snap = nullptr;
uint64_t g_restore_frame = 0;

// Self-test hooks (NX_RB_TEST_ROLLBACK / NX_RB_TEST_PRESS / NX_RB_TEST_REPLAY_PRESS).
uint64_t g_test_frame = 0;
int g_test_back = 0;
bool g_test_done = false;
uint64_t g_test_expected = 0;
uint64_t g_debug_start_frame = 0;  // NX_RB_START_FRAME (tests: start tracking before the fight)

double ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

uint64_t rss_bytes() {
    FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) return 0;
    unsigned long size = 0, rss = 0;
    int n = std::fscanf(f, "%lu %lu", &size, &rss);
    std::fclose(f);
    return n == 2 ? uint64_t(rss) * uint64_t(sysconf(_SC_PAGESIZE)) : 0;
}

// ---- self-test input override --------------------------------------------------------------------------------

struct PressSpec {
    int player = -1;
    uint64_t frame = 0, hold = 1;
    uint64_t buttons = 0;
    int32_t lx = 0, ly = 0;
};

PressSpec g_ref_press, g_replay_press;
bool g_provider_installed = false;

void parse_press(const char* env_name, PressSpec& s) {
    const char* e = std::getenv(env_name);
    if (!e || !*e) return;
    char btn[32] = {};
    unsigned long long f = 0, hold = 1;
    int player = -1;
    if (std::sscanf(e, "%d:%llu:%31[^:]:%llu", &player, &f, btn, &hold) < 3) {
        log("rb: bad %s=%s", env_name, e);
        return;
    }
    struct B {
        const char* name;
        uint64_t bit;
        int32_t lx, ly;
    };
    static const B names[] = {
        {"A", plat::kA, 0, 0},         {"B", plat::kB, 0, 0},         {"X", plat::kX, 0, 0},
        {"Y", plat::kY, 0, 0},         {"L", plat::kL, 0, 0},         {"R", plat::kR, 0, 0},
        {"ZL", plat::kZL, 0, 0},       {"ZR", plat::kZR, 0, 0},       {"Plus", plat::kPlus, 0, 0},
        {"Minus", plat::kMinus, 0, 0}, {"Up", plat::kUp, 0, 0},       {"Down", plat::kDown, 0, 0},
        {"Left", plat::kLeft, 0, 0},   {"Right", plat::kRight, 0, 0}, {"SLeft", 0, -plat::kStickMax, 0},
        {"SRight", 0, plat::kStickMax, 0}, {"SUp", 0, 0, plat::kStickMax}, {"SDown", 0, 0, -plat::kStickMax},
    };
    for (const B& b : names)
        if (std::strcmp(btn, b.name) == 0) {
            s.player = player;
            s.frame = f;
            s.hold = hold ? hold : 1;
            s.buttons = b.bit;
            s.lx = b.lx;
            s.ly = b.ly;
            return;
        }
    log("rb: %s: unknown button %s", env_name, btn);
}

void apply_press(const PressSpec& s, int player, uint64_t frame, plat::PadState& p) {
    if (s.player != player || frame < s.frame || frame >= s.frame + s.hold) return;
    p.buttons |= s.buttons;
    if (s.lx) p.lx = s.lx;
    if (s.ly) p.ly = s.ly;
}

plat::PadState test_provider(int player, uint64_t frame) {
    plat::PadState p = hid::read_local(player);
    apply_press(g_ref_press, player, frame, p);
    if (g_replay_active) apply_press(g_replay_press, player, frame, p);
    return p;
}

void install_test_inputs() {
    if (g_provider_installed) return;
    g_provider_installed = true;
    parse_press("NX_RB_TEST_PRESS", g_ref_press);
    parse_press("NX_RB_TEST_REPLAY_PRESS", g_replay_press);
    if (g_ref_press.player >= 0 || g_replay_press.player >= 0) hid::set_input_provider(test_provider);
}

// ---- page fault logging --------------------------------------------------------------------------------------

inline bool mark_dirty(uint32_t bit_index) {
    size_t word = bit_index >> 6;
    uint64_t mask = 1ull << (bit_index & 63);
    uint64_t prev = __atomic_fetch_or(&g_dirty_bitmap[word], mask, __ATOMIC_RELAXED);
    return (prev & mask) == 0;
}

void record_page_fault(uint64_t page) {
    if (page_excluded(page)) return;
    uint32_t idx = 0;
    if (!page_index(page, idx)) return;
    if (!mark_dirty(idx)) return;  // already logged this frame
    int lid = g_current_log.load(std::memory_order_relaxed);
    if (lid < 0) return;
    Log& lg = g_logs[lid];
    uint32_t pos = lg.count.fetch_add(1, std::memory_order_relaxed);
    if (pos >= kLogCapacity) {
        g_overflow.store(true, std::memory_order_relaxed);
        return;
    }
    uint32_t slot = g_next_slot.fetch_add(1, std::memory_order_relaxed) % kSlotCount;
    std::memcpy(g_slots + size_t(slot) * kPage, reinterpret_cast<const void*>(page), kPage);
    lg.entries[pos] = {page, slot, 0};
}

// Log the pre-images of up to `count` consecutive pages and unprotect them in one mprotect. Pages already dirty in
// this frame are already writable and not copied again.
void record_page_fault_batch(uint64_t page, uint32_t count) {
    int lid = g_current_log.load(std::memory_order_relaxed);
    if (lid >= 0) {
        Log& lg = g_logs[lid];
        for (uint32_t i = 0; i < count; i++) {
            const uint64_t p = page + uint64_t(i) * kPage;
            if (page_excluded(p)) continue;
            uint32_t idx = 0;
            if (!page_index(p, idx)) break;
            if (!mark_dirty(idx)) continue;
            uint32_t pos = lg.count.fetch_add(1, std::memory_order_relaxed);
            if (pos >= kLogCapacity) {
                g_overflow.store(true, std::memory_order_relaxed);
                continue;
            }
            uint32_t slot = g_next_slot.fetch_add(1, std::memory_order_relaxed) % kSlotCount;
            std::memcpy(g_slots + size_t(slot) * kPage, reinterpret_cast<const void*>(p), kPage);
            lg.entries[pos] = {p, slot, 0};
        }
    }
    mprotect(reinterpret_cast<void*>(page), size_t(count) * kPage, PROT_READ | PROT_WRITE);
}

#if NX_RB_IMPL
inline void unprotect_page(uint64_t page) {
    void* p = reinterpret_cast<void*>(page & ~uint64_t(kPage - 1));
    mprotect(p, kPage, PROT_READ | PROT_WRITE);
}
#else
inline void unprotect_page(uint64_t) {}
#endif

// ---- snapshot context ----------------------------------------------------------------------------------------

__attribute__((noinline)) bool capture_ctx(Snapshot& s) {
    s.frame = g_frame.load();
    s.cpu = *g_current_cpu;  // set in on_present
    det::capture_counters(s.virt, s.reads, s.rng);
    // Call getcontext directly here on Linux: wrapping it in another function puts the saved resume context in the
    // wrapper's temporary stack frame, which the resize/memcpy calls below reuse and overwrite (making the restored
    // context skip the g_resuming check and resume one frame late). Directly, the saved RSP is this function's own
    // frame base, so calls made after the save stay below it and the frame survives intact in the stack copy.
#if defined(__ANDROID__)
    rb_ctx_save(*s.uc);
#else
    getcontext(s.uc);
#endif
    std::atomic_signal_fence(std::memory_order_seq_cst);
    if (g_resuming) {
        g_resuming = 0;
        std::atomic_signal_fence(std::memory_order_seq_cst);
        return true;
    }
    uint64_t sp = rb_ctx_sp(*s.uc);
    uint64_t low = sp > kStackMargin ? sp - kStackMargin : sp;
    low &= ~uint64_t(15);
    if (low < g_stack_base) low = g_stack_base;
    s.stack_low = low;
    size_t len = size_t(g_stack_top - low);
    s.stack.resize(len);
    std::memcpy(s.stack.data(), reinterpret_cast<const void*>(low), len);
    return false;
}

// ---- restore -------------------------------------------------------------------------------------------------

#if NX_RB_IMPL
void prot_range(uint64_t start, uint64_t end, int prot) {
    if (end <= start) return;
    mprotect(reinterpret_cast<void*>(start), size_t(end - start), prot);
}

// Sorted page list to mprotect ranges.
void prot_pages(const std::vector<uint64_t>& pages, int prot) {
    size_t i = 0;
    while (i < pages.size()) {
        uint64_t start = pages[i];
        uint64_t last = start;
        size_t j = i + 1;
        while (j < pages.size() && pages[j] == last + kPage) last = pages[j++];
        prot_range(start, last + kPage, prot);
        i = j;
    }
}

static void dbg(const char* s) {
    if (std::getenv("NX_RB_DEBUG_RESTORE")) write(2, s, std::strlen(s));
}

[[noreturn]] void do_restore_and_resume() {
    Snapshot* t = g_restore_snap;
    const uint64_t F = g_restore_frame;
    dbg("rb-restore: begin\n");

    // 1. Pages written in steps >= F: restore from the earliest such log's pre-image (state at S_F).
    std::vector<uint64_t> need;
    for (int lid : g_ring_logs) {
        const Log& lg = g_logs[lid];
        if (lg.step_frame < F) continue;
        uint32_t n = std::min<uint32_t>(lg.count.load(std::memory_order_relaxed), kLogCapacity);
        for (uint32_t i = 0; i < n; i++)
            if (!page_excluded(lg.entries[i].addr)) need.push_back(lg.entries[i].addr);
    }
    std::sort(need.begin(), need.end());
    need.erase(std::unique(need.begin(), need.end()), need.end());
    dbg("rb-restore: need collected\n");

    // Preserve live byte ranges on the pages being restored: copy their current contents now and put them back
    // after the page pre-images have been written, before pages are re-protected read-only.
    struct LiveChunk {
        uint64_t addr;
        std::vector<uint8_t> bytes;
    };
    std::vector<LiveChunk> live;
    for (int i = 0; i < g_live_n; i++) {
        uint64_t lo = g_live[i].lo, hi = g_live[i].hi;
        for (uint64_t p = lo & ~uint64_t(kPage - 1); p < hi; p += kPage) {
            if (!std::binary_search(need.begin(), need.end(), p)) continue;
            uint64_t a = std::max(lo, p);
            uint64_t b = std::min(hi, p + kPage);
            LiveChunk ch;
            ch.addr = a;
            ch.bytes.assign(reinterpret_cast<const uint8_t*>(a), reinterpret_cast<const uint8_t*>(b));
            live.push_back(std::move(ch));
        }
    }

    g_restoring = 1;
    prot_pages(need, PROT_READ | PROT_WRITE);
    dbg("rb-restore: unprotected\n");
    for (uint64_t p : need) {
        const uint8_t* src = nullptr;
        for (int lid : g_ring_logs) {
            const Log& lg = g_logs[lid];
            if (lg.step_frame < F) continue;
            uint32_t n = std::min<uint32_t>(lg.count.load(std::memory_order_relaxed), kLogCapacity);
            auto it = std::lower_bound(lg.entries.begin(), lg.entries.begin() + n, p,
                                       [](const LogEntry& e, uint64_t a) { return e.addr < a; });
            if (it != lg.entries.begin() + n && it->addr == p) {
                src = g_slots + size_t(it->slot) * kPage;
                break;
            }
        }
        if (src) std::memcpy(reinterpret_cast<void*>(p), src, kPage);
    }
    for (const LiveChunk& ch : live)
        std::memcpy(reinterpret_cast<void*>(ch.addr), ch.bytes.data(), ch.bytes.size());
    prot_pages(need, PROT_READ);
    g_restoring = 0;
    dbg("rb-restore: memory restored\n");

    // 2. Forget every log/snapshot except the target; reset the slot ring and start a fresh log for step F.
    int oldcur = g_current_log.exchange(-1, std::memory_order_acq_rel);
    if (oldcur >= 0) retire_log(oldcur);
    for (int lid : g_ring_logs) retire_log(lid);
    g_ring_logs.clear();
    g_live_slots = 0;
    g_next_slot.store(0, std::memory_order_relaxed);
    std::vector<Snapshot*> keep;
    for (Snapshot* s : g_snaps) {
        if (s == t) keep.push_back(s);
        else recycle_snapshot(s);
    }
    g_snaps.clear();
    for (Snapshot* s : keep) g_snaps.push_back(s);
    std::fill(g_dirty_bitmap.begin(), g_dirty_bitmap.end(), 0ull);
    int fresh = alloc_log();
    g_logs[fresh].step_frame = F;
    g_current_log.store(fresh, std::memory_order_release);

    // 3. Restore deterministic state, CPU, host stack and jump.
    det::restore_counters(t->virt, t->reads, t->rng);
    g_frame.store(t->frame);
    *g_current_cpu = t->cpu;
    dbg("rb-restore: counters+cpu\n");
    std::memcpy(reinterpret_cast<void*>(t->stack_low), t->stack.data(), t->stack.size());
    dbg("rb-restore: stack copied\n");
    g_resuming = 1;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    rb_ctx_restore(*t->uc);
    _exit(4);
}

void restore_alt_trampoline() { do_restore_and_resume(); }

bool restore_to(uint64_t frame) {
    Snapshot* target = nullptr;
    for (Snapshot* s : g_snaps)
        if (s->frame == frame) {
            target = s;
            break;
        }
    if (!target) {
        log("rb: rollback target frame %llu not in snapshot window [%llu, %llu]", (unsigned long long)frame,
            (unsigned long long)(g_snaps.empty() ? 0 : g_snaps.front()->frame),
            (unsigned long long)(g_snaps.empty() ? 0 : g_snaps.back()->frame));
        return false;
    }
    g_restore_snap = target;
    g_restore_frame = frame;
#if defined(__ANDROID__)
    nx_call_on_stack(restore_alt_trampoline, g_alt_stack, g_alt_size);
    _exit(5);
#else
    ucontext_t alt;
    getcontext(&alt);
    alt.uc_stack.ss_sp = g_alt_stack;
    alt.uc_stack.ss_size = g_alt_size;
    alt.uc_link = nullptr;
    makecontext(&alt, restore_alt_trampoline, 0);
    setcontext(&alt);
    _exit(5);
#endif
}
#else
bool restore_to(uint64_t) { return false; }
#endif

// Re-protect the pages in a finalized log and prepare it for the ring; also clears its dirty bits for the next
// frame's bitmap reset (the caller clears the bitmap wholesale).
void finalize_log(int lid, uint64_t step_frame) {
    Log& lg = g_logs[lid];
    uint32_t n = std::min<uint32_t>(lg.count.load(std::memory_order_relaxed), kLogCapacity);
    lg.step_frame = step_frame;
    if (n == 0) return;
    std::sort(lg.entries.begin(), lg.entries.begin() + n,
              [](const LogEntry& a, const LogEntry& b) { return a.addr < b.addr; });
    // Dedupe (same page logged twice by racing threads; keep the first pre-image).
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; i++)
        if (m == 0 || lg.entries[i].addr != lg.entries[m - 1].addr) lg.entries[m++] = lg.entries[i];
    lg.count.store(m, std::memory_order_relaxed);
#if NX_RB_IMPL
    uint32_t i = 0;
    while (i < m) {
        uint64_t start = lg.entries[i].addr;
        uint64_t last = start;
        uint32_t j = i + 1;
        while (j < m && lg.entries[j].addr == last + kPage) last = lg.entries[j++].addr;
        prot_range(start, last + kPage, PROT_READ);
        i = j;
    }
#endif
}

void clear_dirty_bits() { std::fill(g_dirty_bitmap.begin(), g_dirty_bitmap.end(), 0ull); }

// Rotate to a fresh current log for `next_step`, finalize the previous one for `prev_step` and append it.
void trim_ring() {
    // Keep at most kWindow logs and always leave room in the circular slot pool for a full new frame. Dropping
    // the oldest log also drops its matching base snapshot S_base.
    while (!g_ring_logs.empty() &&
           (int(g_ring_logs.size()) > kWindow ||
            g_live_slots + kLogCapacity > kSlotCount)) {
        retire_log(g_ring_logs.front());
        g_ring_logs.pop_front();
        if (g_snaps.size() > 1) {
            recycle_snapshot(g_snaps.front());
            g_snaps.pop_front();
        }
        if (int(g_ring_logs.size()) <= kWindow && g_live_slots + kLogCapacity <= kSlotCount) break;
    }
}

void rotate_log(uint64_t prev_step, uint64_t next_step) {
    int fresh = alloc_log();
    g_logs[fresh].step_frame = next_step;
    int old = g_current_log.exchange(fresh, std::memory_order_acq_rel);
    if (old >= 0) {
        uint32_t raw = g_logs[old].count.load(std::memory_order_relaxed);
        if (raw > kLogCapacity) {
            // This step's undo log is incomplete, so no snapshot up to this frame can be restored safely. Drop the
            // window and keep tracking from the fresh snapshot that on_present creates right after this call.
            log("rb: OVERFLOW frame %llu: %u dirty pages > %u; rolling window reset", (unsigned long long)prev_step,
                raw, kLogCapacity);
            for (int lid : g_ring_logs) retire_log(lid);
            g_ring_logs.clear();
            for (Snapshot* s : g_snaps) recycle_snapshot(s);
            g_snaps.clear();
            retire_log(old);
            g_live_slots = std::min<uint32_t>(g_logs[fresh].count.load(std::memory_order_relaxed), kLogCapacity);
        } else {
            finalize_log(old, prev_step);
            uint32_t n = std::min<uint32_t>(g_logs[old].count.load(std::memory_order_relaxed), kLogCapacity);
            g_live_slots += n;
            g_ring_logs.push_back(old);
            if (g_log && prev_step % 600 == 0)
                log("rb: f %llu dirty %u, ring %zu, snaps %zu, live_slots %u, rss %.1f MiB",
                    (unsigned long long)prev_step, n, g_ring_logs.size(), g_snaps.size(), g_live_slots,
                    double(rss_bytes()) / (1024 * 1024));
        }
    }
    trim_ring();
    clear_dirty_bits();
}

bool battle_running() {
    uint32_t w[netplay::kMaxStateWords];
    int n = netplay::state_words(w, netplay::kMaxStateWords);
    if (n < 16) return false;
    for (int k = 0; k < 2; k++) {
        int32_t max = int32_t(w[4 + 6 * k + 1]);
        if (max <= 0 || max > 100000) return false;
    }
    return true;
}

void stop_tracking(uint64_t frame) {
#if NX_RB_IMPL
    if (!g_tracking) return;
    g_tracking = false;
    int oldcur = g_current_log.exchange(-1, std::memory_order_acq_rel);
    if (oldcur >= 0) retire_log(oldcur);
    for (int lid : g_ring_logs) retire_log(lid);
    g_ring_logs.clear();
    for (Snapshot* s : g_snaps) recycle_snapshot(s);
    g_snaps.clear();
    g_live_slots = 0;
    g_next_slot.store(0, std::memory_order_relaxed);
    g_restoring = 1;
    uint32_t n = g_range_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; i++) prot_range(g_ranges[i].start, g_ranges[i].end, PROT_READ | PROT_WRITE);
    g_restoring = 0;
    std::fill(g_dirty_bitmap.begin(), g_dirty_bitmap.end(), 0ull);
    g_excl_n = 0;
    g_live_n = 0;
    t_rollback_main = false;
    audio_resume_after_rollback();
    log("rb: tracking stopped at frame %llu (battle ended)", (unsigned long long)frame);
#else
    (void)frame;
#endif
}

bool start_tracking(CPU& c) {
#if NX_RB_IMPL
    g_current_cpu = &c;
    t_rollback_main = true;
    t_last_fault_page = 0;
    t_fault_run = 0;
    g_battle_idle_frames = 0;
    ensure_logs();
    if (!refresh_ranges()) return false;
    g_excl_n = 2 * guest_other_thread_memory(g_excl, 400);
    g_live_n = 0;
    // Keep the game's own RED/PRUDP connection state live across rollback while still rewinding the input ring and
    // its read cursor/counters (P4AU 1.0.2 offsets; see netplay-rollback.md). The protocol block below 0x6a44 is
    // excluded entirely; the session/connection state above the input-control block shares the same pages as the
    // ring tail and is preserved as live bytes.
    if (const LoadedModule* m = module_at(find_symbol("nnMain"))) {
        const uint64_t mgr = m->base + 0x12a7710;
        add_excl_pair(mgr, mgr + 0x6a44);
        add_live_range(mgr + 0x18438, mgr + 0x18b00);
    }
    audio_pause_for_rollback();
    if (!g_slots)
        g_slots = static_cast<uint8_t*>(mmap(nullptr, size_t(kSlotCount) * kPage, PROT_READ | PROT_WRITE,
                                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    if (g_alt_stack == nullptr)
        g_alt_stack = static_cast<uint8_t*>(mmap(nullptr, g_alt_size, PROT_READ | PROT_WRITE,
                                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    pthread_attr_t attr;
    pthread_getattr_np(pthread_self(), &attr);
    void* base = nullptr;
    size_t sz = 0;
    pthread_attr_getstack(&attr, &base, &sz);
    pthread_attr_destroy(&attr);
    g_stack_base = reinterpret_cast<uint64_t>(base);
    g_stack_top = g_stack_base + sz;
    // pthread_attr_getstack includes the thread's TLS/TCB at the top of the mapping; restoring our copy over it
    // would roll back thread-local state of libc/drivers. Stop below the entry frame of the host thread instead.
    if (uint64_t ceiling = plat::thread_stack_top(); ceiling > g_stack_base && ceiling < g_stack_top)
        g_stack_top = ceiling;

    Snapshot* s = alloc_snapshot();
    s->frame = g_frame.load();
    g_snaps.push_back(s);

    // Arm the current log and tracking before protecting pages: other guest threads (audio, sdk) may store into
    // guest memory as soon as the protection changes.
    int lid = alloc_log();
    g_logs[lid].step_frame = s->frame;
    g_current_log.store(lid, std::memory_order_release);
    clear_dirty_bits();
    g_tracking = true;

    uint32_t n = g_range_count.load();
    if (g_log)
        log("rb: tracking started at frame %llu: %u ranges, %u pages, rss %.1f MiB", (unsigned long long)s->frame, n,
            g_total_pages, double(rss_bytes()) / (1024 * 1024));
    for (uint32_t i = 0; i < n; i++) prot_range(g_ranges[i].start, g_ranges[i].end, PROT_READ);
    if (capture_ctx(*s)) return true;  // resumed into the base snapshot
    return false;
#else
    (void)c;
    return false;
#endif
}

}  // namespace

// ---- public API ----------------------------------------------------------------------------------------------

void set_enabled(bool on) { g_session_enabled.store(on, std::memory_order_relaxed); }
bool enabled() { return g_session_enabled.load(std::memory_order_relaxed); }
void set_boundary_hook(BoundaryHook fn) { g_boundary_hook = fn; }
void set_resume_hook(ResumeHook fn) { g_resume_hook = fn; }
bool in_replay() { return g_replay_active; }
uint64_t replay_until() { return g_replay_until_frame; }
bool tracking_active() { return g_tracking; }
uint64_t oldest_frame() { return g_snaps.empty() ? 0 : g_snaps.front()->frame; }

namespace {
std::mutex g_q_m;
std::condition_variable g_q_cv;
int g_q_active = 0;
bool g_q_paused = false;
bool g_q_held = false;
}  // namespace

void quiesce_enter() {
    std::unique_lock lk(g_q_m);
    g_q_cv.wait(lk, [] { return !g_q_paused; });
    g_q_active++;
}

void quiesce_leave() {
    std::lock_guard lk(g_q_m);
    if (--g_q_active == 0 && g_q_paused) g_q_cv.notify_all();
}

void quiesce_begin() {
    {
        std::unique_lock lk(g_q_m);
        if (!g_q_held) {
            g_q_paused = true;
            g_q_held = true;
            g_q_cv.wait(lk, [] { return g_q_active == 0; });
        }
    }
    guest_quiesce_begin();
}

void quiesce_end() {
    guest_quiesce_end();
    std::lock_guard lk(g_q_m);
    if (g_q_held) {
        g_q_held = false;
        g_q_paused = false;
        g_q_cv.notify_all();
    }
}

void shutdown() {
    if (g_tracking) stop_tracking(g_frame.load());
    g_replay_active = false;
    audio_resume_after_rollback();
}

bool request_rollback(uint64_t frame, uint64_t until) {
    if (!g_tracking) return false;
    quiesce_begin();
    g_replay_active = true;
    g_replay_until_frame = until;
    if (!restore_to(frame)) {
        g_replay_active = false;
        quiesce_end();
        return false;
    }
    return true;
}

bool fault_handler(void* addr) {
#if NX_RB_IMPL
    if (!g_tracking) return false;
    uint64_t page = reinterpret_cast<uint64_t>(addr) & ~uint64_t(kPage - 1);
    if (!in_tracked_range(page)) return false;
    if (!g_restoring) {
        static const bool batch_enabled = [] {
            const char* e = std::getenv("NX_RB_BATCH");
            return !(e && e[0] == '0');
        }();
        if (t_rollback_main && batch_enabled) {
            if (t_last_fault_page && page == t_last_fault_page + kPage) {
                ++t_fault_run;
                if (t_fault_run >= 2) {
                    uint32_t n = 1;
                    while (n < kFaultBatch && in_tracked_range(page + uint64_t(n) * kPage)) ++n;
                    record_page_fault_batch(page, n);
                    t_last_fault_page = page + uint64_t(n - 1) * kPage;
                    return true;
                }
            } else {
                t_fault_run = 0;
            }
            t_last_fault_page = page;
        }
        record_page_fault(page);
    }
    unprotect_page(page);
    return true;
#else
    (void)addr;
    return false;
#endif
}

void prepare_host_write(uint64_t addr, size_t size) {
#if NX_RB_IMPL
    if (!g_tracking || g_restoring || !size) return;
    uint64_t p = addr & ~uint64_t(kPage - 1);
    uint64_t end = (addr + size + kPage - 1) & ~uint64_t(kPage - 1);
    for (; p < end; p += kPage)
        if (in_tracked_range(p)) {
            record_page_fault(p);
            unprotect_page(p);
        }
#else
    (void)addr;
    (void)size;
#endif
}

void on_present(CPU& c) {
    static bool env_parsed = false;
    if (!env_parsed) {
        env_parsed = true;
        const char* enable_env = std::getenv("NX_ROLLBACK");
        const char* test_env = std::getenv("NX_RB_TEST_ROLLBACK");
        g_log = std::getenv("NX_RB_LOG") != nullptr;
        if (const char* sf = std::getenv("NX_RB_START_FRAME")) g_debug_start_frame = std::strtoull(sf, nullptr, 10);
        install_test_inputs();
        if (test_env && *test_env) {
            unsigned long long f = 0;
            int b = 0;
            if (std::sscanf(test_env, "%llu:%d", &f, &b) == 2 && b > 0) g_test_frame = f, g_test_back = b;
            g_log = true;
            set_enabled(true);
        } else if (enable_env && enable_env[0] == '1') {
            set_enabled(true);
        }
    }
    if (!enabled()) {
        if (g_boundary_hook) g_boundary_hook(c, g_frame.load());
        return;
    }
    g_current_cpu = &c;

    uint64_t f = g_frame.load();
    if (!g_tracking) {
        if (g_debug_start_frame ? f >= g_debug_start_frame : battle_running()) {
            if (start_tracking(c)) {  // resumed into the base snapshot
                if (g_resume_hook) g_resume_hook(c, f);
                return;
            }
            if (g_tracking && g_boundary_hook) g_boundary_hook(c, f);
            if (g_tracking && g_test_frame && f == g_test_frame && !g_test_done && !g_replay_active) {
                g_test_done = true;
                uint64_t target = f - uint64_t(g_test_back);
                g_test_expected = netplay::state_hash();
                log("rb: test rollback: frame %llu -> restore frame %llu (%d back), expected state %016llx",
                    (unsigned long long)f, (unsigned long long)target, g_test_back,
                    (unsigned long long)g_test_expected);
                request_rollback(target, f);
            }
            return;
        }
        if (g_boundary_hook) g_boundary_hook(c, f);
        return;
    }

    // Leave the fight when the game no longer reports both characters active for a while (match over / menus).
    if (!g_replay_active) {
        if (battle_running()) {
            g_battle_idle_frames = 0;
        } else if (++g_battle_idle_frames >= 30) {
            g_battle_idle_frames = 0;
            stop_tracking(f);
            if (g_boundary_hook) g_boundary_hook(c, f);
            return;
        }
    }

    // The parked sound thread's per-frame update runs on the game thread before the boundary is snapshotted, so
    // voice pools keep recycling and this work is part of the rollback-able state. Reset the sequential fault run:
    // a new frame's first fault can start a new batch even if it continues the previous frame's last page.
    audio_rollback_tick();
    t_last_fault_page = 0;
    t_fault_run = 0;

    // 1. Rotate the undo log: previous step (f-1) finalizes, fresh current log starts for step f.
    rotate_log(f - 1, f);

    // 2. Snapshot S_f (captured before the boundary hook; resuming here skips the hook).
    Snapshot* s = alloc_snapshot();
    s->frame = f;
    g_snaps.push_back(s);
    if (capture_ctx(*s)) {
        if (g_resume_hook) g_resume_hook(c, f);
        return;
    }

    bool replay_done = false;
    if (g_replay_active && f == g_replay_until_frame) {
        g_replay_active = false;
        replay_done = true;
        if (g_log) log("rb: replay complete at frame %llu (state %016llx)", (unsigned long long)f,
                       (unsigned long long)netplay::state_hash());
        if (g_test_frame && g_test_expected) {
            uint64_t got = netplay::state_hash();
            log("rb: rollback test complete at frame %llu: state %016llx expected %016llx %s", (unsigned long long)f,
                (unsigned long long)got, (unsigned long long)g_test_expected,
                got == g_test_expected ? "MATCH" : "MISMATCH");
        }
    }

    if (g_boundary_hook) g_boundary_hook(c, f);

    if (g_test_frame && f == g_test_frame && !g_test_done && !g_replay_active) {
        g_test_done = true;
        uint64_t target = f - uint64_t(g_test_back);
        g_test_expected = netplay::state_hash();
        log("rb: test rollback: frame %llu -> restore frame %llu (%d back), expected state %016llx",
            (unsigned long long)f, (unsigned long long)target, g_test_back, (unsigned long long)g_test_expected);
        request_rollback(target, f);
    }
    if (replay_done) quiesce_end();
}

}  // namespace nx::rollback
#endif
