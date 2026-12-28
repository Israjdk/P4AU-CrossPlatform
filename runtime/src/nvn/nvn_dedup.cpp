// Per-submit upload reuse (docs/nvn/DEBUG.md #30). A draw's buffers are copied from guest memory into the upload
// ring when it is replayed; the same camera block, scene constants and vertex buffers were copied again for every
// draw that bound them (~130 KB per draw, 50-70 MB per frame). Within one submit guest memory only changes through
// inline uniform updates (UpdateUniformBuffer, which invalidates what it overlaps) and compute results (ranges a
// dispatch writes are read from their written copy, nvn_written.cpp, and invalidated here): a copy made once can
// serve every later draw of the submit that binds the same bytes.
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "nvn_draw_state.h"

namespace nx::nvn {
uint64_t hash_memory(const uint8_t* p, uint64_t size);  // nvn_sampler.cpp
}

namespace nx::nvn::replay {

namespace {

struct Entry {
    uint64_t size = 0, padded = 0;
    Upload upload;
};
uint64_t g_saved = 0, g_copied = 0;

// By host address; several sizes of one address are rare, so the latest one is kept. An open-addressing table
// instead of a std::map + small front cache: every bound guest buffer of every draw looks up its copy here, and the
// tree walk plus a node allocation per distinct buffer of each submit was a measurable part of a fight frame's
// replay. Invalidated entries become tombstones; dedup_reset bumps the generation (O(1)).
// A slot of the current generation with p == nullptr is a tombstone (invalidated): probes continue past it.
struct Slot {
    const uint8_t* p = nullptr;
    uint64_t generation = 0;
    uint64_t size = 0, padded = 0;
    Upload upload;
};
constexpr uint32_t kSlotBits = 14, kSlots = 1u << kSlotBits, kSlotMask = kSlots - 1;
Slot g_table[kSlots];
std::vector<uint32_t> g_used_slots;  // indices inserted in this generation (for invalidation)
uint64_t g_generation = 1;
uint32_t g_filled = 0;  // live entries + tombstones

uint32_t slot_hash(const uint8_t* p) {
    return uint32_t(((uintptr_t(p) >> 4) * 11400714819323198485ull) >> (64 - kSlotBits));
}

Slot* find_slot(const uint8_t* p) {
    uint32_t i = slot_hash(p);
    for (uint32_t n = 0; n < kSlots; n++, i = (i + 1) & kSlotMask) {
        Slot& s = g_table[i];
        if (s.generation != g_generation) return nullptr;
        if (s.p == p) return &s;  // p is never null here: null marks a tombstone
    }
    return nullptr;
}

// The slot for p (updated in place if present), or null when the table is too full to hold another entry.
Slot* insert_slot(const uint8_t* p) {
    uint32_t i = slot_hash(p);
    Slot* dead = nullptr;
    for (uint32_t n = 0; n < kSlots; n++, i = (i + 1) & kSlotMask) {
        Slot& s = g_table[i];
        if (s.generation != g_generation) {  // end of the probe chain: this slot is empty
            if (!dead && g_filled >= kSlots * 3 / 4) return nullptr;
            Slot* dst = dead ? dead : &s;
            if (!dead) {
                g_filled++;
                g_used_slots.push_back(i);
            }
            dst->p = p, dst->generation = g_generation;
            return dst;
        }
        if (s.p == p) return &s;  // live entry for this address (tombstones have p == nullptr)
        if (!s.p && !dead) dead = &s;
    }
    return nullptr;
}

// NX_UPLOAD_STATS: bytes copied per kind, and of those the bytes equal to the last copy of the same address and size.
struct KindStats {
    uint64_t copies = 0, bytes = 0, same = 0;
};
KindStats g_kind[kUploadKinds];
std::unordered_map<const uint8_t*, std::pair<uint64_t, uint64_t>> g_last_hash;  // address -> (size, hash)

bool upload_stats_on() {
    static const bool on = std::getenv("NX_UPLOAD_STATS") != nullptr;
    return on;
}

void count_copy(const uint8_t* p, uint64_t size) {
    KindStats& k = g_kind[g_upload_kind < kUploadKinds ? g_upload_kind : kUploadOther];
    k.copies++, k.bytes += size;
    const uint64_t h = hash_memory(p, size);
    auto& last = g_last_hash[p];
    if (last.first == size && last.second == h) k.same += size;
    last = {size, h};
}

}  // namespace

UploadKind g_upload_kind = kUploadOther;

Upload dedup_upload(const uint8_t* p, uint64_t size, uint64_t padded, uint64_t align) {
    if (!p || !size) {
        Upload u = upload_alloc(padded, align);
        std::memset(u.ptr, 0, padded);
        return u;
    }
    static const bool off = std::getenv("NX_NO_DEDUP") != nullptr;  // bisecting: a fresh copy every time
    Slot* s = off ? nullptr : find_slot(p);
    if (s && s->size == size && s->padded == padded && s->upload.offset % align == 0) {
        g_saved += padded;
        return s->upload;
    }
    Upload u;
    if (g_upload_kind != kUploadOther && cache_upload(p, size, padded, align, u)) {  // nvn_buffer_cache.cpp
        if (!off && (s || (s = insert_slot(p)))) *s = {p, g_generation, size, padded, u};
        return u;
    }
    u = upload_alloc(padded, align);
    std::memcpy(u.ptr, p, size);
    if (padded > size) std::memset(u.ptr + size, 0, padded - size);
    if (upload_stats_on()) count_copy(p, size);
    if (!off && (s || (s = insert_slot(p)))) *s = {p, g_generation, size, padded, u};
    g_copied += padded;
    return u;
}

void dedup_reset() {
    g_generation++;
    g_used_slots.clear();
    g_filled = 0;
}

void dedup_invalidate(const uint8_t* p, uint64_t size) {
    const uintptr_t lo = reinterpret_cast<uintptr_t>(p), hi = lo + size;
    for (uint32_t idx : g_used_slots) {
        Slot& s = g_table[idx];
        if (s.generation != g_generation || !s.p) continue;
        const uintptr_t sp = reinterpret_cast<uintptr_t>(s.p);
        if (sp < hi && sp + s.size > lo) s.p = nullptr;  // tombstone: overlapping range changed
    }
}

// c[0], the NVN driver's constants, as far as shaders read them (docs/nvn/TRANSLATOR.md): buffer descriptors
// {u64 GPU address; u32 size} of what is bound, which compute shaders search to find the buffer an address falls in
// (they wrote garbage with a zero table), and the maximum point size.
std::array<uint8_t, 0x1000> driver_constants(ShaderStage stage, int st) {
    std::array<uint8_t, 0x1000> c0{};
    auto put = [&](uint32_t at, const Range& r) {
        if (at + 12 > c0.size()) return;
        std::memcpy(c0.data() + at, &r.address, 8);
        uint32_t size = uint32_t(std::min<uint64_t>(r.size, 0xFFFFFFFFu));
        std::memcpy(c0.data() + at + 8, &size, 4);
    };
    if (stage == ShaderStage::Compute) {
        for (int n = 0; n < 16; n++) put(0x210 + 0x10 * n, g_state.uniforms[st][n]);
        for (int n = 0; n < 16; n++) put(0x310 + 0x10 * n, g_state.storage[st][n]);
    } else {
        int hw = stage == ShaderStage::Fragment ? 4 : 0;  // Maxwell stage numbers: vertex 0, fragment 4
        for (int n = 0; n < 16; n++) put(0x110 + 0x100 * hw + 0x10 * n, g_state.storage[st][n]);
        float max_point = 64.0f;
        std::memcpy(c0.data() + 0x610, &max_point, 4);
    }
    return c0;
}

void dedup_log() {
    if (g_copied + g_saved)
        log("nvn: uploads copied %.1f MB, reused %.1f MB", double(g_copied) / 1e6, double(g_saved) / 1e6);
    g_copied = g_saved = 0;
    static const char* names[kUploadKinds] = {"other", "vertex", "index", "uniform/storage"};
    for (int k = 0; k < kUploadKinds; k++) {
        KindStats& s = g_kind[k];
        if (s.copies)
            log("nvn: uploads of %s: %llu copies, %.1f MB, %.0f%% the same as their last copy", names[k],
                (unsigned long long)s.copies, double(s.bytes) / 1e6, 100.0 * double(s.same) / double(s.bytes));
        s = {};
    }
}

}  // namespace nx::nvn::replay
