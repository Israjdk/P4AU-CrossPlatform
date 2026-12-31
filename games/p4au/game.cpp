// Persona 4 Arena Ultimax (010075A016A3A000, 1.0.0 USA): what the shared runtime needs to know about the game, and
// what only P4AU needs. Arc System Works' engine on nn::gfx over NVN (SDK 12.3.3); one BNSH per shader stage in
// romfs data/shader (games/p4au/tools/bnsh_shaders.py); films are data/movie*/*.mp4 through nn::movie (subsdk0).
// Notes: README.md.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>

#include <nx/game.h>
#include <nx/runtime.h>

#include "custom_ost.h"
#include "game_presence.h"
#include "netplay/determinism.h"
#include "platform.h"

namespace nx {

const game::Info game::kInfo = {"p4au", "Persona 4 Arena Ultimax", 0x010075A016A3A000ull, "io.github.p4aurecomp",
                                "private/p4au", 0 /* main.npdm: no system resource (SDK 12) */};

namespace {

// glslc, NVN's run-time GLSL compiler, may be linked but the game ships its shaders precompiled.
void glslc_fail(CPU& c) {
    log("p4au: %s called: run-time shader compilation is not supported", hle_current_name());
    c.x[0] = 0;
}

void glslc_nop(CPU& c) { c.x[0] = 0; }

// Copy every fputs line into the log (assertion messages), then do the real one.
void fputs_logged(CPU& c) {
    static const uint64_t real = find_symbol("fputs");
    const char* s = reinterpret_cast<const char*>(c.x[0]);
    if (s) {
        size_t n = 0;
        while (n < 1024 && s[n]) n++;
        std::string line(s, n);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        log("[guest fputs] %s", line.c_str());
    }
    if (real) call(c, real);
    else c.x[0] = 0;
}

// nninitStartup initializes g_StandardAllocator with isCacheEnabled = true. When P4AU calls operator new[](0) ->
// malloc(0), TlsHeapCache::Allocate(0) returns nullptr, which makes StandardAllocator::Allocate flush the thread's
// TlsHeapCache (TlsHeapCache::Finalize -> UncacheSmallMemoryList) and corrupts cross-thread free lists. Disabling the
// thread-local cache makes StandardAllocator use CentralHeap directly under its lock.
void std_alloc_init(CPU& c) {
    static const uint64_t real = find_symbol("_ZN2nn3mem17StandardAllocator10InitializeEPvmb");
    c.x[3] = 0;
    if (real) call(c, real);
}

// ---- debugging hooks (NX_P4AU_DEBUG=1) ----
uint64_t g_main = 0;
Fn g_orig_b1470 = nullptr, g_orig_563c = nullptr;

void hook_b1470(CPU& c) {
    uint64_t single = g_main + 0x1298908, obj = ld<uint64_t>(single), vt = obj ? ld<uint64_t>(obj) : 0;
    log("p4au dbg: b1470(x0 %llx x1 %llx w2 %u) singleton+0 %llx vt %s [1] %s", (unsigned long long)c.x[0],
        (unsigned long long)c.x[1], uint32_t(c.x[2]), (unsigned long long)obj, describe(vt).c_str(),
        vt ? describe(ld<uint64_t>(vt + 8)).c_str() : "-");
    g_orig_b1470(c);
}

void hook_563c(CPU& c) {
    uint64_t o = c.x[2], vt = o ? ld<uint64_t>(o) : 0;
    log("p4au dbg: 563c(x0 %llx x1 %llx x2 %llx) [x2] %s [[x2]] %s", (unsigned long long)c.x[0],
        (unsigned long long)c.x[1], (unsigned long long)o, describe(vt).c_str(),
        vt ? describe(ld<uint64_t>(vt)).c_str() : "-");
    g_orig_563c(c);
}

bool readable(uint64_t p, uint64_t size);

// NX_NET_TRACE=1: log who calls the game's UDP wrapper functions (main+3b4cf4 recvfrom, main+3b4e4c sendto).
Fn g_net_recv_orig = nullptr, g_net_send_orig = nullptr;
void trace_net_call(const char* op, CPU& c) {
    static std::mutex m;
    static std::map<std::tuple<uint64_t, uint64_t, uint64_t>, int> seen;
    std::lock_guard lk(m);
    const uint64_t lr = c.x[30];
    int& n = seen[{lr, c.x[2], c.x[0]}];
    if (n++ >= 3) return;
    uint64_t fp = c.x[29];
    std::string chain;
    for (int k = 0; k < 4 && fp && (fp & 7) == 0 && readable(fp, 16); k++) {
        chain += " < " + describe(ld<uint64_t>(fp + 8));
        fp = ld<uint64_t>(fp);
    }
    log("p4au net %s: this %llx len %llu arg3 %llx lr %s%s", op, (unsigned long long)c.x[0],
        (unsigned long long)c.x[2], (unsigned long long)c.x[3], describe(lr).c_str(), chain.c_str());
}
void hook_net_recv(CPU& c) { trace_net_call("recv", c); g_net_recv_orig(c); }
void hook_net_send(CPU& c) { trace_net_call("send", c); g_net_send_orig(c); }

Fn g_t_send = nullptr, g_t_adapt_send = nullptr, g_t_recv = nullptr;
std::mutex g_trace_m;
void trace_t_send(CPU& c) {
    const uint64_t lr = c.x[30], obj = c.x[0], buf = c.x[1], len = c.x[2];
    {
        std::lock_guard lk(g_trace_m);
        static std::map<std::tuple<uint64_t, uint64_t>, int> seen;
        int& n = seen[{lr, len}];
        if (n++ < 4) {
            std::string hex;
            if (buf && len && len <= 128 && readable(buf, len)) {
                const uint8_t* p = reinterpret_cast<const uint8_t*>(buf);
                char t[4];
                for (uint64_t i = 0; i < len; i++) {
                    std::snprintf(t, sizeof t, "%02x ", p[i]);
                    hex += t;
                }
            }
            log("p4au t send: obj %llx len %llu lr %s data %s", (unsigned long long)obj, (unsigned long long)len,
                describe(lr).c_str(), hex.c_str());
        }
    }
    g_t_send(c);
}
void trace_t_adapt(CPU& c) {
    {
        std::lock_guard lk(g_trace_m);
        static std::map<uint64_t, int> seen;
        int& n = seen[c.x[30]];
        if (n++ < 4)
            log("p4au t adapt_send: obj %llx arg1 %llx lr %s", (unsigned long long)c.x[0], (unsigned long long)c.x[1],
                describe(c.x[30]).c_str());
    }
    g_t_adapt_send(c);
}
void trace_t_recv(CPU& c) {
    {
        std::lock_guard lk(g_trace_m);
        static std::map<uint64_t, int> seen;
        int& n = seen[c.x[30]];
        if (n++ < 4)
            log("p4au t recv: obj %llx buf %llx len %llu lr %s", (unsigned long long)c.x[0], (unsigned long long)c.x[1],
                (unsigned long long)c.x[2], describe(c.x[30]).c_str());
    }
    g_t_recv(c);
}

void hook(const LoadedModule* m, uint32_t off, Fn& orig, Fn fn) {
    // Native execution (NX_NCE, Android) has no recompiled function table: these debugging hooks are for the
    // recompiler builds only. Do not dereference m->table there (a stale NX_P4AU_FOCUS=1 in config.txt crashed boot).
    if (!m || !m->table || off >= m->info->text_size) {
        orig = nullptr;
        log("p4au: hook main+%x skipped (no function table in this build)", off);
        return;
    }
    orig = m->table[off / 4];
    if (orig) m->table[off / 4] = fn;
    else log("p4au: no function at main+%x to hook", off);
}

// ---- call counting (NX_P4AU_HOOKS="29868,cc424,..."): who calls these main functions, with what, every 3 s ----
// Only calls through the function table (virtual and other indirect calls) are seen. Counted by (function, caller,
// x0, x1, result). Input chain: the npad device (vtable main+6489c8) has +0x18 Update (main+29418), +0x20
// IsPressed(bit) (main+29868) and +0x28 IsConnected (main+298a0); the button mappers above it (vtables main+64cb88,
// main+64cbf0) have IsPressed(logical button) at main+cc424 and main+cc740.
constexpr int kMaxHooks = 16;
uint32_t g_hook_off[kMaxHooks];
Fn g_hook_orig[kMaxHooks];
std::mutex g_in_m;
std::map<std::tuple<int, uint64_t, uint64_t, uint64_t, uint64_t>, uint64_t> g_in_counts;
uint64_t g_in_last = 0;

void in_count(int k, CPU& c, uint64_t lr, uint64_t obj, uint64_t arg) {
    std::lock_guard lk(g_in_m);
    g_in_counts[{k, lr, obj, arg, c.x[0]}]++;
    uint64_t now = plat::monotonic_ns();
    if (now - g_in_last < 3'000'000'000ull) return;
    g_in_last = now;
    log("p4au calls: %zu kinds in the last 3 s", g_in_counts.size());
    for (const auto& [key, n] : g_in_counts)
        log("  main+%x x0 %llx x1 %#llx -> %#llx  x%llu  from %s", g_hook_off[std::get<0>(key)],
            (unsigned long long)std::get<2>(key), (unsigned long long)std::get<3>(key),
            (unsigned long long)std::get<4>(key), (unsigned long long)n, describe(std::get<1>(key)).c_str());
    g_in_counts.clear();
}

template <int K>
void counted(CPU& c) {
    uint64_t lr = c.x[30], x0 = c.x[0], x1 = c.x[1];
    g_hook_orig[K](c);
    in_count(K, c, lr, x0, x1);
}

template <int... K>
constexpr std::array<Fn, sizeof...(K)> counted_fns(std::integer_sequence<int, K...>) {
    return {&counted<K>...};
}

void hook_counted(const LoadedModule* m, const char* list) {
    static constexpr auto fns = counted_fns(std::make_integer_sequence<int, kMaxHooks>{});
    int k = 0;
    for (const char* p = list; *p && k < kMaxHooks;) {
        char* end = nullptr;
        uint32_t off = uint32_t(std::strtoul(p, &end, 16));
        if (end == p) break;
        g_hook_off[k] = off;
        hook(m, off, g_hook_orig[k], fns[k]);
        if (g_hook_orig[k]) log("p4au: counting calls to main+%x", off), k++;
        p = *end ? end + 1 : end;
    }
}

// ---- menu focus (NX_P4AU_FOCUS=1): log the menu input gates whenever they change ----
// The menu input helpers (main+8b500 and its siblings) ignore a button unless the "input lock" word (singleton
// main+1ade8a8, +0x30) is 0 and strcmp(focus, caller's screen name) == 0. The focus is a stack of 32-byte names at
// main+1ade3c0 indexed by the int at main+1ade500, or the name at main+1ade508 when the int at main+1ade504 is set.
// Checked once a frame from the first npad device's Update (main+29418).
Fn g_focus_orig = nullptr;

void focus_check(CPU& c) {
    g_focus_orig(c);
    auto str = [](uint64_t a) {
        const char* p = reinterpret_cast<const char*>(a);
        size_t n = 0;
        while (n < 32 && p[n]) n++;
        return std::string(p, n);
    };
    int32_t idx = ld<int32_t>(g_main + 0x1ade500), flag = ld<int32_t>(g_main + 0x1ade504);
    std::string s = "index " + std::to_string(idx) + " override " + std::to_string(flag) + " [" + str(g_main + 0x1ade508) +
                    "] lock " + std::to_string(ld<int32_t>(g_main + 0x1ade8a8 + 0x30)) + " stack:";
    for (int k = 0; k <= idx && k < 10; k++) s += " [" + str(g_main + 0x1ade3c0 + 32ull * k) + "]";
    static std::string last;
    static const uint64_t t0 = plat::monotonic_ns();
    if (s != last) log("p4au focus at %.1f s: %s", (plat::monotonic_ns() - t0) / 1e9, s.c_str()), last = s;
    // The story select (object main+23bf0b8): state, chapter tab, cursor, zoom, the card under the cursor per tab,
    // and the first cards' screen positions (main+1c28c9c, 0xa8 apart) that the hover test (main+2a9df0) uses.
    if (std::getenv("NX_P4AU_STORY")) {
        uint64_t o = g_main + 0x23bf0b8, cards = g_main + 0x1c28c9c;
        char b[512];
        int n = std::snprintf(b, sizeof b, "state %d tab %d cursor %.0f,%.0f zoom %.2f hover %d %d %d %d cards:",
                              ld<int32_t>(o), ld<int32_t>(o + 0x3c), ld<float>(o + 0x78), ld<float>(o + 0x7c),
                              ld<float>(o + 0x1494), ld<int32_t>(o + 0x58), ld<int32_t>(o + 0x5c), ld<int32_t>(o + 0x60),
                              ld<int32_t>(o + 0x64));
        for (int k = 0; k < 4 && n < int(sizeof b) - 40; k++)
            n += std::snprintf(b + n, sizeof b - n, " %.0f,%.0f", ld<float>(cards + 0xa8ull * k), ld<float>(cards + 0xa8ull * k + 4));
        static std::string story;
        if (story != b) log("p4au story at %.1f s: %s", (plat::monotonic_ns() - t0) / 1e9, b), story = b;
    }
    // NX_P4AU_PEEK=<hex address>,<count>,<hex step>: those words of guest memory, logged when they change.
    if (const char* e = std::getenv("NX_P4AU_PEEK")) {
        unsigned long long a = 0, step = 0;
        int count = 0;
        if (std::sscanf(e, "%llx,%d,%llx", &a, &count, &step) == 3 && module_at(a) == nullptr) {
            std::string v;
            for (int k = 0; k < count && k < 64; k++) {
                char w[12];
                std::snprintf(w, sizeof w, " %08x", ld<uint32_t>(a + step * k));
                v += w;
            }
            static std::string last_peek;
            if (v != last_peek) log("p4au peek at %.1f s:%s", (plat::monotonic_ns() - t0) / 1e9, v.c_str()), last_peek = v;
        }
    }
}

// ---- battle state for netplay's desync check (netplay::state_words / state_hash) ----
// Found by comparing snapshots of main's image and of the heap blocks it points to during a fight (NX_DET_SNAP, a
// Versus Yu against Yosuke where Yosuke walks, pushes Yu into the corner and hits him) and by reading the code:
// - main+19d1ac0: the round clock: +0 the round's length in seconds (99), +4 frames left, +8 frames gone, +0xc
//   seconds left (the first four words, which the hash log prints).
// - main+183ac40: pointers to the two characters (player 1, player 2; heap objects 0x2b410 apart). Per character
//   +0xc74 health (Yu 9500, Yosuke 8500 at full), +0xc78 maximum health, +0xc7c a second health word, +0xc90 x
//   (integer: Yu -260000 and Yosuke +260000 at the start), +0xc94 y, +0xca8 a frame counter.
// - main+19d1b6c..main+19d1c70: one 0x28-byte entry per object the camera follows (floats, +0 x).
// - The game's four Mersenne Twisters (mt19937ar-cok, main+5e9fc seeds one, main+5ea68 draws): an array of 0x9d0-byte
//   generators whose pointer is at main+68b358 (main+d52c allocates it, 4 of them). Per generator: words left before
//   the next refill (+0x9c0), the next word's index (+0x9c8 is a pointer into the state), and state words 0 and 623.
//   main+e20b8 and main+e20e0 seed the first two at boot with the milliseconds since start-up: a different seed in
//   every run until deterministic mode made the clock a function of the frame.
// Heap pointers are read only when they point into committed guest memory (outside a fight they may be stale or 0).
bool readable(uint64_t p, uint64_t size) {
    if (!p) return false;
    VmInfo v = vm_query(p);
    return v.state != kMemFree && p + size <= v.addr + v.size;
}

int battle_state(uint32_t* w, int max) {
    if (!g_main || max < 128) return 0;
    // Title update 1.0.2 (main.bin, 16290 functions): the globals below moved from 1.0.0's offsets
    // (clock 0x19d1ac0 -> 0x19d9ae0, characters 0x183ac40 -> 0x1842c60, camera 0x19d1b6c -> 0x19d9b8c, all +0x8020,
    // and the Mersenne array pointer 0x68b358 -> 0x68f358). The character object's own layout is unchanged.
    constexpr uint64_t kClockOff = 0x19d9ae0, kCharsOff = 0x1842c60, kCameraOff = 0x19d9b8c, kMtOff = 0x68f358;
    int n = 0;
    for (uint32_t off = 0; off < 16; off += 4) w[n++] = ld<uint32_t>(g_main + kClockOff + off);
    for (uint64_t k = 0; k < 2; k++) {
        uint64_t ch = ld<uint64_t>(g_main + kCharsOff + 8 * k);
        bool ok = readable(ch, 0xcb0);
        // A character object the fight's load has just allocated holds whatever that memory had before (on frames
        // 2800-2810 of the N1 route: x, y and the counter differ between a PC and a phone, reused memory the GPU had
        // written) until the game sets it up a few frames later: its words count only once they look set up.
        if (ok) {
            const int32_t hp = int32_t(ld<uint32_t>(ch + 0xc74)), max = int32_t(ld<uint32_t>(ch + 0xc78));
            const int32_t x = int32_t(ld<uint32_t>(ch + 0xc90)), y = int32_t(ld<uint32_t>(ch + 0xc94));
            const int32_t ctr = int32_t(ld<uint32_t>(ch + 0xca8));
            ok = max > 0 && max <= 100000 && hp >= -100000 && hp <= max && x > -100000000 && x < 100000000 &&
                 y > -100000000 && y < 100000000 && ctr >= 0 && ctr < 100000000;
        }
        for (uint32_t off : {0xc74u, 0xc78u, 0xc7cu, 0xc90u, 0xc94u, 0xca8u}) w[n++] = ok ? ld<uint32_t>(ch + off) : 0;
    }
    for (uint32_t off = 0; off < 0x19d1c70 - 0x19d1b6c; off += 4) w[n++] = ld<uint32_t>(g_main + kCameraOff + off);
    uint64_t mts = ld<uint64_t>(g_main + kMtOff);
    for (uint64_t k = 0; k < 4; k++) {
        uint64_t mt = mts + k * 0x9d0;
        bool ok = readable(mts, 4 * 0x9d0);
        w[n++] = ok ? ld<uint32_t>(mt + 0x9c0) : 0;
        w[n++] = ok ? uint32_t((ld<uint64_t>(mt + 0x9c8) - mt) / 4) : 0;
        w[n++] = ok ? ld<uint32_t>(mt) : 0;
        w[n++] = ok ? ld<uint32_t>(mt + 623 * 4) : 0;
    }
    return n;
}

}  // namespace

NX_HLE("fputs", fputs_logged);
NX_HLE("_ZN2nn3mem17StandardAllocator10InitializeEPvmb", std_alloc_init);

NX_HLE("glslcInitialize", glslc_fail);
NX_HLE("glslcCompile", glslc_fail);
NX_HLE("glslcCompilePreSpecialized", glslc_fail);
NX_HLE("glslcCompileSpecialized", glslc_fail);
NX_HLE("glslcFinalize", glslc_nop);
NX_HLE("glslcSetAllocator", glslc_nop);
NX_HLE("glslcGetDefaultOptions", glslc_nop);
NX_HLE("glslcGetVersion", glslc_nop);

void game::after_init() {
    // P4AU never sets the window origin: NVN's default, lower-left (nvn_device.cpp). In a fight it draws ~7 MB of
    // vertices a frame that are all the same as the frame before: the buffer cache across submits
    // (nvn_buffer_cache.cpp) keeps them on the GPU (7.3 -> 0.03 MB copied a frame). config.txt's
    // NX_BUFFER_CACHE=0 turns it off.
#if defined(_WIN32)
    if (!std::getenv("NX_ORIGIN_MODE")) _putenv_s("NX_ORIGIN_MODE", "0");
    if (!std::getenv("NX_BUFFER_CACHE")) _putenv_s("NX_BUFFER_CACHE", "1");
    // D24S8 as native D24_UNORM_S8_UINT where the GPU supports it: the format the game asks for, less bandwidth.
    if (!std::getenv("NX_D24S8")) _putenv_s("NX_D24S8", "1");
    // No compute or storage images in the game: skip STORAGE usage so framebuffer compression stays on.
    if (!std::getenv("NX_IMAGE_STORAGE")) _putenv_s("NX_IMAGE_STORAGE", "0");
    // One submit part per frame instead of splitting at 150 draws.
    if (!std::getenv("NX_SUBMIT_CHUNK_DRAWS")) _putenv_s("NX_SUBMIT_CHUNK_DRAWS", "0");
    // Render-target copies in GENERAL instead of changing layout to TRANSFER_* and back.
    if (!std::getenv("NX_COPY_GENERAL")) _putenv_s("NX_COPY_GENERAL", "1");
    // Whole-target pending clears as transfer clears instead of an empty render pass: on Intel the empty passes
    // cost ~0.4 ms/frame at 720p in this game (Android already used this path; NX_CLEARS_PASS=1 keeps the old one).
    if (!std::getenv("NX_CLEARS_TRANSFER")) _putenv_s("NX_CLEARS_TRANSFER", "1");
    // Dynamic uniform buffer offsets: a fight's descriptor sets drop ~4x (505 peak to ~115 at 720p), and with them
    // the CPU spent in vkAllocateDescriptorSets/vkUpdateDescriptorSets every frame (report Windows 27/12: ~500 sets,
    // ~1300 UBOs per submit on an i3-10110U). Same tested Android route; NX_DYNAMIC_UBO=0 turns it off.
    if (!std::getenv("NX_DYNAMIC_UBO")) _putenv_s("NX_DYNAMIC_UBO", "1");
    // Replay/present worker thread: the game's render thread returns after recording while the NVN replay and
    // vkQueueSubmit happen on another core, instead of logic + recording + replay + wait in series every frame
    // (~30 fps on a 2-core i3). NX_REPLAY_THREAD=0 turns it off.
    if (!std::getenv("NX_REPLAY_THREAD")) _putenv_s("NX_REPLAY_THREAD", "1");
#else
    setenv("NX_ORIGIN_MODE", "0", 0);
    setenv("NX_BUFFER_CACHE", "1", 0);
    setenv("NX_D24S8", "1", 0);
    setenv("NX_IMAGE_STORAGE", "0", 0);
    setenv("NX_SUBMIT_CHUNK_DRAWS", "0", 0);
    setenv("NX_COPY_GENERAL", "1", 0);
#endif
    const LoadedModule* m = module_at(find_symbol("nnMain"));
    if (!m) return;
    g_main = m->base;
    netplay::set_state_reader(battle_state);
    nx::ost::install_game_hooks(m->base);
    if (std::getenv("NX_P4AU_DEBUG")) {
        hook(m, 0xb1470, g_orig_b1470, hook_b1470);
        hook(m, 0x563c, g_orig_563c, hook_563c);
    }
    if (const char* list = std::getenv("NX_P4AU_HOOKS")) hook_counted(m, list);
    if (std::getenv("NX_NET_TRACE")) {
        hook(m, 0x3b4cf4, g_net_recv_orig, hook_net_recv);
        hook(m, 0x3b4e4c, g_net_send_orig, hook_net_send);
        hook(m, 0x3bb218, g_t_send, trace_t_send);
        hook(m, 0x3bb7d4, g_t_adapt_send, trace_t_adapt);
        hook(m, 0x3bb858, g_t_recv, trace_t_recv);
    }
    if (std::getenv("NX_P4AU_FOCUS")) hook(m, 0x29418, g_focus_orig, focus_check);
}
void game::renderer_start() {}
void game::first_frame() {}

namespace presence {

bool character_codes(char out[2][4]) {
    if (!g_main || !out) return false;
    constexpr uint64_t kCharsOff = 0x1842c60;  // P4AU 1.0.2: pointers to the two fight character objects
    constexpr uint64_t kModelNameOff = 0x14e8;  // e.g. "bc000_05" (Yu), "ce032_00" (Chie)
    char codes[2][4] = {};
    for (int k = 0; k < 2; k++) {
        const uint64_t ch = ld<uint64_t>(g_main + kCharsOff + 8 * k);
        if (!readable(ch, kModelNameOff + 4)) return false;
        for (int i = 0; i < 2; i++) {
            const uint8_t b = ld<uint8_t>(ch + kModelNameOff + uint64_t(i));
            if (b >= 'a' && b <= 'z') codes[k][i] = char(b - 'a' + 'A');
            else if (b >= 'A' && b <= 'Z') codes[k][i] = char(b);
            else return false;
        }
        codes[k][2] = '\0';
        std::memcpy(out[k], codes[k], 4);
    }
    return true;
}

void screen_mode(char out[24]) {
    if (!out) return;
    out[0] = '\0';
    if (!g_main) return;
    constexpr uint64_t kFocusIdx = 0x1ade500, kFocusFlag = 0x1ade504;
    constexpr uint64_t kFocusOverride = 0x1ade508, kFocusStack = 0x1ade3c0;
    if (!readable(g_main + kFocusIdx, 8) || !readable(g_main + kFocusStack, 32)) return;
    const int32_t idx = ld<int32_t>(g_main + kFocusIdx);
    const int32_t flag = ld<int32_t>(g_main + kFocusFlag);
    // Fixed stack buffer, no heap allocation: this runs in the main loop while the game is busy loading/playing.
    char names[33 * 33] = {};
    size_t len = 0;
    auto add_name = [&](uint64_t addr) {
        if (!readable(addr, 32) || len + 33 >= sizeof names) return;
        for (int i = 0; i < 32; i++) {
            const uint8_t b = ld<uint8_t>(addr + uint64_t(i));
            if (!b) break;
            names[len++] = char(b);
        }
        names[len++] = '|';
    };
    if (flag) add_name(g_main + kFocusOverride);
    if (idx >= 0 && idx < 32)
        for (int32_t k = 0; k <= idx; k++) add_name(g_main + kFocusStack + 32ull * uint64_t(k));
    if (std::strstr(names, "ScoreAttack")) std::memcpy(out, "score_attack", 13);
    else if (std::strstr(names, "GoldenArena") || std::strstr(names, "GArena"))
        std::memcpy(out, "golden_arena", 13);
    else if (std::strstr(names, "Story")) std::memcpy(out, "story", 6);
    else if (std::strstr(names, "Training")) std::memcpy(out, "training", 9);
    else if (std::strstr(names, "Arcade")) std::memcpy(out, "arcade", 7);
}

}  // namespace presence

}  // namespace nx
