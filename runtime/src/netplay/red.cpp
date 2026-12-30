// Rollback inside P4AU's RED (nn::nex) online fights. See red.h.
#include "red.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#include <nx/runtime.h>

#include "custom_ost_net.h"
#include "determinism.h"
#include "platform.h"
#include "rewind.h"

namespace nx {
namespace red {

namespace {

// Game globals (P4AU main, update 1.0.2; fixed offsets in main's image on every platform):
//   net manager             main+0x12a7710
//     +0x18394            u8  connection slot (0/1)
//     +0x1839c            u16 shared input read cursor (incremented once per frame by main+0x98da8)
//     +0x18384+slot*4+p*2 u16 history write count for player p (0/1)
//     +0x6a44+slot*0x8ca0+p*0x4650  u16 history ring, indexed by game frame
//   battle context          main+0x1aed3d0 (for reference; the inputs are consumed into it from the ring)
constexpr uint64_t kOffNetMgr = 0x12a7710;
constexpr uint64_t kOffSlot = 0x18394;
constexpr uint64_t kOffReadCursor = 0x1839c;
constexpr uint64_t kOffCounts = 0x18384;
constexpr uint64_t kOffRing = 0x6a44;
constexpr uint64_t kRingStride = 0x8ca0;
constexpr uint64_t kPlayerStride = 0x4650;
constexpr uint64_t kRingEntries = kPlayerStride / 2;  // 9000 u16 per player

constexpr uint16_t kNeutralInput = 0x0005;  // the pad value the game reports with no buttons/directions pressed

bool readable(uint64_t a, size_t n) {
    if (!a) return false;
    VmInfo v = vm_query(a);
    return v.state != kMemFree && v.state != kMemInaccessible && a + n <= v.addr + v.size;
}

uint64_t main_base() {
    static const uint64_t b = [] {
        const LoadedModule* m = module_at(find_symbol("nnMain"));
        return m ? m->base : uint64_t(NX_BASE);
    }();
    return b;
}

// ---- host-side maps (never rolled back) ----------------------------------------------------------------------

std::mutex g_m;
std::map<uint32_t, uint16_t> g_real_remote;   // game input frame -> confirmed remote pad value
std::map<uint32_t, uint16_t> g_used_remote;   // game input frame -> remote value the simulation has seen
std::map<uint32_t, uint64_t> g_present_of;    // game input frame -> present frame whose boundary precedes it
std::map<uint32_t, uint16_t> g_prefill;       // future ring slots we filled with predictions
// Testing aid (NX_RED_TEST_LATENCY=N frames): delay publishing received remote inputs into g_real_remote, so
// prediction/rollback paths run even on loopback. Default 0 = use every received input immediately.
struct PendingInput {
    uint16_t value;
    uint64_t release_ns;
};
std::map<uint32_t, PendingInput> g_pending_real;
int g_fake_latency_frames = 0;
std::atomic<uint64_t> g_last_pkt_ns{0};
int g_local_side = -1;                        // 0/1 as the game labels this peer in its input packets
uint32_t g_max_real_frame = 0;
bool g_have_real = false;
uint32_t g_last_rc = 0;       // last game input cursor seen at a present boundary
bool g_have_last_rc = false;
uint32_t g_round_epoch = 0;   // increments at every arm (new battle / new round after a reset)
bool g_need_restart = false;  // cursor reset detected: pause tracking and re-arm cleanly
bool g_replay_seen = false;
bool g_verbose = false;
bool g_logged_once = false;
std::atomic<bool> g_active{false};
std::atomic<bool> g_in_battle{false};
std::atomic<int> g_pending{0};
std::atomic<uint64_t> g_rollbacks{0};
int g_battle_idle = 0;
uint64_t g_last_log_frame = 0;
uint64_t g_underflows = 0;

uint64_t now_ns() { return plat::monotonic_ns(); }

void publish_real_locked(uint32_t k, uint16_t v) {
    g_real_remote[k] = v;
    if (!g_have_real || k > g_max_real_frame) {
        g_max_real_frame = k;
        g_have_real = true;
    }
}

void clear_host_maps_locked() {
    g_real_remote.clear();
    g_used_remote.clear();
    g_present_of.clear();
    g_prefill.clear();
    g_pending_real.clear();
    g_max_real_frame = 0;
    g_have_real = false;
    g_underflows = 0;
}

struct StateDigest {
    uint64_t all = 0, clock = 0, chars = 0, camera = 0;
    uint32_t frames_gone = 0;
};

uint64_t hash_words(const uint32_t* w, int lo, int hi) {
    uint64_t h = 1469598103934665603ull;
    for (int i = lo; i < hi; i++) {
        h ^= w[i];
        h *= 1099511628211ull;
    }
    return h;
}

StateDigest gameplay_state_digest() {
    uint32_t w[netplay::kMaxStateWords];
    const int n = netplay::state_words(w, netplay::kMaxStateWords);
    // battle_state(): 4 round-clock words + 6 per character * 2 + 65 camera/follow words = 81 gameplay words;
    // the trailing 16 are the game's Mersenne Twister states, whose seeds can differ between the two boot clocks.
    StateDigest d;
    d.all = hash_words(w, 0, std::min(n, 81));
    d.clock = hash_words(w, 0, std::min(n, 4));
    d.chars = hash_words(w, 4, std::min(n, 16));
    d.camera = hash_words(w, 16, std::min(n, 81));
    d.frames_gone = n >= 4 ? w[2] : 0;
    return d;
}

void promote_pending_locked(uint64_t now) {
    for (auto it = g_pending_real.begin(); it != g_pending_real.end();) {
        if (it->second.release_ns <= now) {
            publish_real_locked(it->first, it->second.value);
            it = g_pending_real.erase(it);
        } else {
            ++it;
        }
    }
}

bool battle_state_valid() {
    uint32_t w[netplay::kMaxStateWords];
    int n = netplay::state_words(w, netplay::kMaxStateWords);
    if (n < 16) return false;
    for (int k = 0; k < 2; k++) {
        int32_t mx = int32_t(w[4 + 6 * k + 1]);
        if (mx <= 0 || mx > 100000) return false;
    }
    return true;
}

// The battle scene sets up both character objects several seconds before the round starts: while the VS screen /
// "Sincronizando..." loading transition is still up, the round clock holds frames_gone == 0. Rolling back there
// restores half-loaded scene state and freezes the game, so only arm once the clock has actually started.
bool battle_clock_started() {
    uint32_t w[netplay::kMaxStateWords];
    const int n = netplay::state_words(w, netplay::kMaxStateWords);
    return n >= 4 && w[2] > 0;
}

uint16_t last_real_before(uint32_t frame) {
    auto it = g_real_remote.lower_bound(frame);
    if (it == g_real_remote.begin()) return kNeutralInput;
    --it;
    return it->second;
}

// Fill the remote player's history ring for frame `rc` (and a small lookahead) with real inputs where known, else
// hold-last prediction. Records which value was prepared for the frame that will be consumed next.
void inject_remote(uint64_t present_frame, uint16_t* out_used, uint32_t* out_rc, bool* out_real) {
    uint16_t* used_val = nullptr;
    uint32_t rc = 0;
    bool have_real = false;
    uint16_t val = kNeutralInput;
    {
        std::lock_guard lk(g_m);
        const uint64_t base = main_base();
        const uint64_t mgr = base + kOffNetMgr;
        if (!readable(mgr + kOffSlot, 1) || !readable(mgr + kOffReadCursor, 2)) return;
        const int slot = ld<uint8_t>(mgr + kOffSlot);
        rc = ld<uint16_t>(mgr + kOffReadCursor);
        const int side = g_local_side == 0 || g_local_side == 1 ? g_local_side : (slot & 1);
        const int remote = 1 - side;
        if (slot < 0 || slot > 3 || rc >= kRingEntries) return;
        const uint64_t ring = mgr + kOffRing + uint64_t(slot) * kRingStride + uint64_t(remote) * kPlayerStride;
        if (!readable(ring, size_t(kPlayerStride))) return;
        // A new round restarts the game's input frame counter/cursor near 0 (KO / round transition). Outside replay
        // that means every host map entry belongs to the old round; drop them and stop tracking so the next round
        // starts from a clean rollback window instead of reusing round-1 inputs.
        if (!rollback::in_replay() && g_have_last_rc && g_last_rc > 64 && rc + 16 < g_last_rc) {
            const uint32_t old_rc = g_last_rc;
            clear_host_maps_locked();
            g_need_restart = true;
            g_have_last_rc = false;
            log("red: round/input cursor reset (%u -> %u), restarting tracking", old_rc, rc);
        }
        g_last_rc = rc;
        g_have_last_rc = true;
        // Look ahead up to 12 frames so the game's own pacing/prefetch always finds a prepared value.
        for (uint32_t k = rc; k < rc + 12 && k < kRingEntries; k++) {
            auto rit = g_real_remote.find(k);
            uint16_t v = rit != g_real_remote.end() ? rit->second : last_real_before(k);
            // Write only when the slot doesn't already hold this value (saves dirty-page traps).
            if (ld<uint16_t>(ring + uint64_t(k) * 2) != v) st<uint16_t>(ring + uint64_t(k) * 2, v);
            g_prefill[k] = v;
        }
        auto pit = g_prefill.find(rc);
        auto rit = g_real_remote.find(rc);
        if (rit != g_real_remote.end()) {
            val = rit->second;
            have_real = true;
        } else {
            val = pit != g_prefill.end() ? pit->second : last_real_before(rc);
        }
        g_used_remote[rc] = val;
        g_present_of[rc] = present_frame;
        if (used_val) *used_val = val;
        // prune old host state
        if (rc > 300) {
            const uint32_t cut = rc - 300;
            for (auto it = g_real_remote.begin(); it != g_real_remote.end() && it->first < cut;)
                it = g_real_remote.erase(it);
            for (auto it = g_used_remote.begin(); it != g_used_remote.end() && it->first < cut;)
                it = g_used_remote.erase(it);
            for (auto it = g_present_of.begin(); it != g_present_of.end() && it->first < cut;)
                it = g_present_of.erase(it);
            for (auto it = g_prefill.begin(); it != g_prefill.end() && it->first < cut;)
                it = g_prefill.erase(it);
        }
    }
    if (out_rc) *out_rc = rc;
    if (out_real) *out_real = have_real;
    (void)used_val;
}

void red_resume_hook(CPU& c, uint64_t frame) {
    if (!g_active.load(std::memory_order_relaxed)) return;
    g_replay_seen = true;
    uint32_t rc = 0;
    bool real = false;
    inject_remote(frame, nullptr, &rc, &real);
    if (g_verbose || !g_logged_once)
        log("red: resume at present %llu, prepared input frame %u (%s)", (unsigned long long)frame, rc,
            real ? "real" : "predicted");
    g_logged_once = true;
    (void)c;
}

void red_boundary_hook(CPU& c, uint64_t frame) {
    (void)c;
    if (!g_active.load(std::memory_order_relaxed)) return;
    uint32_t rc = 0;
    bool real = false;
    inject_remote(frame, nullptr, &rc, &real);
    if (g_need_restart) return;

    // Pending frames for the HUD: simulated frames ahead of the newest confirmed remote input.
    {
        std::lock_guard lk(g_m);
        int pending = 0;
        if (g_have_real && rc > 0 && rc - 1 > g_max_real_frame)
            pending = int(std::min<uint32_t>(rc - 1 - g_max_real_frame, 12));
        g_pending.store(pending, std::memory_order_relaxed);
    }

    static const uint32_t hash_every = [] {
        const char* e = std::getenv("NX_RED_HASH_EVERY");
        const int v = e ? std::atoi(e) : 0;
        return v > 0 ? uint32_t(v) : 0u;
    }();
    const bool replay_now = rollback::in_replay();
    if (hash_every) {
        const int pend = g_pending.load(std::memory_order_relaxed);
        if (g_replay_seen && !replay_now) {
            const StateDigest d = gameplay_state_digest();
            log("red: replay state epoch=%u rc=%u hash=%016llx clk=%016llx chr=%016llx cam=%016llx fg=%u pend=%d",
                g_round_epoch, rc, (unsigned long long)d.all, (unsigned long long)d.clock,
                (unsigned long long)d.chars, (unsigned long long)d.camera, d.frames_gone, pend);
        }
        if (!replay_now && (rc % hash_every) == 0) {
            const StateDigest d = gameplay_state_digest();
            log("red: state epoch=%u rc=%u hash=%016llx clk=%016llx chr=%016llx cam=%016llx fg=%u pend=%d",
                g_round_epoch, rc, (unsigned long long)d.all, (unsigned long long)d.clock,
                (unsigned long long)d.chars, (unsigned long long)d.camera, d.frames_gone, pend);
        }
    }
    if (replay_now) g_replay_seen = true;
    else if (!replay_now && g_replay_seen) g_replay_seen = false;

    if (!rollback::in_replay()) {
        // Find the earliest already-simulated frame whose prediction was wrong now that the real input arrived.
        // Conflicts whose snapshot is already outside the rollback window are accepted (marked resolved) so they do
        // not mask newer, still rollback-able conflicts.
        const uint64_t oldest = rollback::oldest_frame();
        uint32_t conflict = 0;
        uint64_t conflict_present = 0;
        bool found = false;
        {
            std::lock_guard lk(g_m);
            for (auto& [k, used] : g_used_remote) {
                if (k >= rc) continue;
                auto rit = g_real_remote.find(k);
                if (rit == g_real_remote.end() || rit->second == used) continue;
                auto pit = g_present_of.find(k);
                if (pit == g_present_of.end() || pit->second < oldest) {
                    used = rit->second;
                    if (pit == g_present_of.end() || g_underflows++ % 60 == 0)
                        log("red: input for frame %u arrived too late (snapshot %llu outside window %llu)", k,
                            (unsigned long long)(pit == g_present_of.end() ? 0 : pit->second),
                            (unsigned long long)oldest);
                    continue;
                }
                if (!found || k < conflict) {
                    found = true;
                    conflict = k;
                    conflict_present = pit->second;
                }
            }
        }
        if (found) {
            const uint64_t n = g_rollbacks.load(std::memory_order_relaxed) + 1;
            g_rollbacks.store(n, std::memory_order_relaxed);
            if (g_verbose || n <= 5 || (n % 50) == 0)
                log("red: rollback #%llu to present %llu (input frame %u, at frame %llu, pending %d)",
                    (unsigned long long)n, (unsigned long long)conflict_present, conflict,
                    (unsigned long long)frame, g_pending.load());
            // No locks held here: on success the stack is abandoned and resumed at the target snapshot.
            if (!rollback::request_rollback(conflict_present, frame)) {
                log("red: rollback to present %llu failed (window reset)", (unsigned long long)conflict_present);
                std::lock_guard lk(g_m);
                auto rit = g_real_remote.find(conflict);
                if (rit != g_real_remote.end()) g_used_remote[conflict] = rit->second;
            }
            return;
        }
        if (g_verbose && frame != g_last_log_frame && (frame % 30) == 0) {
            g_last_log_frame = frame;
            std::lock_guard lk(g_m);
            const uint64_t mgr = main_base() + kOffNetMgr;
            const int slot = readable(mgr + kOffSlot, 1) ? ld<uint8_t>(mgr + kOffSlot) : -1;
            uint16_t c0 = 0, c1 = 0;
            if (slot >= 0 && slot < 4) {
                c0 = ld<uint16_t>(mgr + kOffCounts + uint64_t(slot) * 4 + 0);
                c1 = ld<uint16_t>(mgr + kOffCounts + uint64_t(slot) * 4 + 2);
            }
            log("red: present %llu rc %u local %d counts %u/%u real_max %u pending %d rollbacks %llu",
                (unsigned long long)frame, rc, g_local_side, c0, c1, g_max_real_frame,
                g_pending.load(), (unsigned long long)g_rollbacks.load());
        }
    }
}

}  // namespace

// ---- called from hle_net.cpp ----------------------------------------------------------------------------------

void on_datagram(int gfd, bool tx, const uint8_t* b, size_t len) {
    (void)gfd;
    if (!b || len < 52) return;
    if (!(b[0] == 0xea && b[1] == 0xd0 && b[2] == 0x01 && b[3] == 0x00)) return;
    if (b[34] != 0x23 || b[35] != 0x00) return;  // game input message (type 0x23)
    const uint32_t frame = uint32_t(b[40] | (b[41] << 8));  // sender's write count (newest input = frame-1)
    const int side = b[48];
    const int count = b[49];
    if (side < 0 || side > 1 || count <= 0 || count > 20) return;
    const uint64_t now = now_ns();
    {
        std::lock_guard lk(g_m);
        g_last_pkt_ns.store(now, std::memory_order_relaxed);
        if (tx) {
            if (g_local_side != side) {
                if (g_local_side < 0) log("red: local side %d (game input packets)", side);
                g_local_side = side;
            }
        } else {
            if (g_local_side < 0) g_local_side = 1 - side;
            if (side == g_local_side) return;  // looped/own packet: not the remote
            promote_pending_locked(now);
            const uint64_t release = now + uint64_t(g_fake_latency_frames) * 16'666'667ull;
            for (int i = 0; i < count; i++) {
                if (uint32_t(frame) <= uint32_t(i)) break;
                const uint32_t k = frame - 1 - uint32_t(i);
                const uint16_t v = uint16_t(b[50 + i * 2] | (b[51 + i * 2] << 8));
                if (g_fake_latency_frames > 0) {
                    // Keep the first (earliest) release time for a frame; later packets repeat the same history.
                    if (g_real_remote.find(k) == g_real_remote.end() &&
                        g_pending_real.find(k) == g_pending_real.end())
                        g_pending_real[k] = PendingInput{v, release};
                } else {
                    publish_real_locked(k, v);
                }
            }
        }
    }
}

void pre_present(CPU& c) {
    (void)c;
    // The replay engine is opt-in (NX_RED_ROLLBACK=1) while it is stabilised: by default RED runs untouched, while
    // the HUD still reports live RED combat state (ping + pending input frames) without touching game memory.
    static const bool rollback_enabled = [] {
        const char* e = std::getenv("NX_RED_ROLLBACK");
        return e && e[0] == '1';
    }();
    if (!rollback_enabled) {
        const uint64_t now = now_ns();
        const uint64_t last = g_last_pkt_ns.load(std::memory_order_relaxed);
        const bool peer_recent = last != 0 && now - last < 5'000'000'000ull;
        const bool in_fight = battle_state_valid();
        const bool on = peer_recent && in_fight;
        const bool was_on = g_active.exchange(on, std::memory_order_relaxed);
        g_in_battle.store(on, std::memory_order_relaxed);
        if (!on) {
            if (was_on) {
                std::lock_guard lk(g_m);
                clear_host_maps_locked();
                g_have_last_rc = false;
            }
            g_pending.store(0, std::memory_order_relaxed);
            g_fake_latency_frames = 0;
            return;
        }
        std::lock_guard lk(g_m);
        promote_pending_locked(now);
        const uint64_t mgr = main_base() + kOffNetMgr;
        if (readable(mgr + kOffSlot, 1) && readable(mgr + kOffReadCursor, 2)) {
            uint32_t rc = ld<uint16_t>(mgr + kOffReadCursor);
            int pending = 0;
            if (g_have_real && rc > 0 && rc - 1 > g_max_real_frame)
                pending = int(std::min<uint32_t>(rc - 1 - g_max_real_frame, 12));
            g_pending.store(pending, std::memory_order_relaxed);
            if (rc > 300) {
                const uint32_t cut = rc - 300;
                for (auto it = g_real_remote.begin(); it != g_real_remote.end() && it->first < cut;)
                    it = g_real_remote.erase(it);
            }
        }
        return;
    }
    static const bool verbose_env = std::getenv("NX_RED_VERBOSE") != nullptr;
    g_verbose = verbose_env;
    static const int latency_env = [] {
        const char* e = std::getenv("NX_RED_TEST_LATENCY");
        int v = e ? std::atoi(e) : 0;
        return v > 0 ? std::min(v, 30) : 0;
    }();
    g_fake_latency_frames = latency_env;
    const uint64_t now = now_ns();
    {
        std::lock_guard lk(g_m);
        promote_pending_locked(now);
    }
    if (g_need_restart) {
        g_need_restart = false;
        g_active.store(false, std::memory_order_relaxed);
        g_in_battle.store(false, std::memory_order_relaxed);
        g_pending.store(0);
        g_replay_seen = false;
        rollback::set_boundary_hook(nullptr);
        rollback::set_resume_hook(nullptr);
        rollback::set_enabled(false);
        rollback::shutdown();
        log("red: rollback paused after round reset (epoch %u)", g_round_epoch);
        return;
    }
    const uint64_t last = g_last_pkt_ns.load(std::memory_order_relaxed);
    const bool peer_recent = last != 0 && now - last < 5'000'000'000ull;
    const bool in_fight = battle_state_valid();
    if (!g_active.load(std::memory_order_relaxed)) {
        if (peer_recent && in_fight && battle_clock_started()) {
            {
                std::lock_guard lk(g_m);
                clear_host_maps_locked();
                g_have_last_rc = false;
            }
            g_battle_idle = 0;
            g_logged_once = false;
            g_last_log_frame = 0;
            g_pending.store(0);
            g_rollbacks.store(0);
            g_replay_seen = false;
            g_need_restart = false;
            ++g_round_epoch;
            det::start_runtime_session(0);  // deterministic RNG + clock continuing from the host tick (no timer jump)
            rollback::set_resume_hook(red_resume_hook);
            rollback::set_boundary_hook(red_boundary_hook);
            rollback::set_enabled(true);
            g_active.store(true, std::memory_order_relaxed);
            g_in_battle.store(true, std::memory_order_relaxed);
            log("red: rollback armed in RED battle (side %d, epoch %u, enabled deterministic re-simulation)",
                g_local_side, g_round_epoch);
        }
        return;
    }
    g_in_battle.store(in_fight, std::memory_order_relaxed);
    if (!in_fight) {
        if (++g_battle_idle >= 30) {
            g_battle_idle = 0;
            g_active.store(false, std::memory_order_relaxed);
            g_in_battle.store(false, std::memory_order_relaxed);
            g_pending.store(0);
            rollback::set_boundary_hook(nullptr);
            rollback::set_resume_hook(nullptr);
            rollback::set_enabled(false);
            rollback::shutdown();
            log("red: rollback disarmed (battle ended)");
        }
    } else {
        g_battle_idle = 0;
        if (!peer_recent && last != 0) {
            g_active.store(false, std::memory_order_relaxed);
            g_in_battle.store(false, std::memory_order_relaxed);
            g_pending.store(0);
            rollback::set_boundary_hook(nullptr);
            rollback::set_resume_hook(nullptr);
            rollback::set_enabled(false);
            rollback::shutdown();
            log("red: rollback disarmed (peer silent)");
        }
    }
}

bool active() { return g_active.load(std::memory_order_relaxed); }
bool in_battle() { return g_in_battle.load(std::memory_order_relaxed); }
int rollback_frames() { return g_pending.load(std::memory_order_relaxed); }
uint64_t rollback_count() { return g_rollbacks.load(std::memory_order_relaxed); }

uint64_t rtt_ns() {
    const nx::ost::PingSnapshot p = nx::ost::ping_snapshot();
    return p.peer && p.has_rtt ? uint64_t(p.rtt_ms) * 1'000'000ull : 0;
}

}  // namespace red
}  // namespace nx
