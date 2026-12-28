// The GPU's busy time per frame at the real load (NX_GPU_PROFILE=3; docs/nvn/android-perf/PHASE4.md G0). The per-pass
// profile (NX_GPU_PROFILE=1, nvn_debug.cpp) waits for every submit, so the GPU idles between frames and its clock
// drops: it measured a slower GPU than the game runs on. Here each queued part of a submit or present gets a timestamp
// at its start and its end in its slot's own query pool, and the results are read when the slot is retired (its
// fences passed: no wait). Logged every 60 presents: busy = the parts' summed lengths, span = first start to last
// end of each slot, and the GPU clock from sysfs when readable.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "nvn_vk.h"

namespace nx::nvn {

using namespace nx::vk;

namespace {

constexpr uint32_t kSlots = 8, kParts = 8;
constexpr uint32_t kPassPerPart = 64, kPassQueries = kParts * kPassPerPart;
VkQueryPool g_pools[kSlots] = {};
double g_period_ns = 1.0;
double g_busy_ns = 0, g_span_ns = 0;
double g_busy_replay_ns = 0, g_busy_present_ns = 0;
uint64_t g_parts = 0, g_not_ready = 0;
// NX_GPU_PASSES=1 (with NX_GPU_PROFILE=3): timestamps at the per-pass marks, attributed to the preceding mark's label.
VkQueryPool g_pass_pools[kSlots] = {};
std::vector<std::string> g_pass_labels[kSlots];
uint32_t g_pass_marks[kSlots][kParts] = {};
thread_local uint32_t g_pass_slot = UINT32_MAX, g_pass_part = 0;
thread_local VkCommandBuffer g_pass_cb = VK_NULL_HANDLE;
std::map<std::string, std::pair<double, uint64_t>> g_pass_totals;

uint64_t read_sysfs(const char* path) {
    FILE* f = std::fopen(path, "r");
    if (!f) return 0;
    unsigned long long v = 0;
    if (std::fscanf(f, "%llu", &v) != 1) v = 0;
    std::fclose(f);
    return v;
}

}  // namespace

bool gpu_busy_on() {
    static const bool on = [] {
        const char* e = std::getenv("NX_GPU_PROFILE");
        return e && std::atoi(e) == 3;
    }();
    return on;
}

bool gpu_passes_on() {
    static const bool on = [] {
        const char* e = std::getenv("NX_GPU_PASSES");
        return e && std::atoi(e) != 0 && gpu_busy_on();
    }();
    return on;
}

void gpu_busy_part_begin(uint32_t slot, uint32_t part, VkCommandBuffer cb) {
    if (!gpu_busy_on() || slot >= kSlots || part >= kParts) return;
    if (!g_pools[slot]) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 2 * kParts;
        p_vkCreateQueryPool(vk_device(), &qi, nullptr, &g_pools[slot]);
        static bool once = false;
        if (!once) {
            once = true;
            VkPhysicalDeviceProperties props{};
            p_vkGetPhysicalDeviceProperties(vk_physical(), &props);
            g_period_ns = props.limits.timestampPeriod;
            log("gpu busy: timestamps on (NX_GPU_PROFILE=3), period %.2f ns", g_period_ns);
        }
    }
    p_vkCmdResetQueryPool(cb, g_pools[slot], 2 * part, 2);
    p_vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_pools[slot], 2 * part);
    if (gpu_passes_on()) {
        if (!g_pass_pools[slot]) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kPassQueries;
            p_vkCreateQueryPool(vk_device(), &qi, nullptr, &g_pass_pools[slot]);
            g_pass_labels[slot].resize(kPassQueries);
        }
        p_vkCmdResetQueryPool(cb, g_pass_pools[slot], part * kPassPerPart, kPassPerPart);
        g_pass_marks[slot][part] = 0;
        for (uint32_t k = 0; k < kPassPerPart; k++) g_pass_labels[slot][part * kPassPerPart + k].clear();
        g_pass_slot = slot, g_pass_part = part, g_pass_cb = cb;
    }
}

void gpu_pass_mark(VkCommandBuffer cb, const std::string& label) {
    if (!gpu_passes_on() || g_pass_slot >= kSlots || g_pass_part >= kParts || cb != g_pass_cb) return;
    const uint32_t slot = g_pass_slot, part = g_pass_part;
    if (!g_pass_pools[slot] || cb == VK_NULL_HANDLE) return;
    const uint32_t n = g_pass_marks[slot][part];
    if (n + 1 >= kPassPerPart) return;
    p_vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pass_pools[slot], part * kPassPerPart + n);
    g_pass_labels[slot][part * kPassPerPart + n] = label;
    g_pass_marks[slot][part] = n + 1;
}

void gpu_busy_part_end(uint32_t slot, uint32_t part, VkCommandBuffer cb) {
    if (!gpu_busy_on() || slot >= kSlots || part >= kParts || !g_pools[slot]) return;
    p_vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pools[slot], 2 * part + 1);
    if (gpu_passes_on() && g_pass_pools[slot] && slot == g_pass_slot && part == g_pass_part && cb == g_pass_cb) {
        const uint32_t n = g_pass_marks[slot][part];
        if (n > 0 && n < kPassPerPart)
            p_vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pass_pools[slot], part * kPassPerPart + n);
    }
}

void gpu_busy_retired(uint32_t slot, uint32_t queued, bool replay) {
    if (!gpu_busy_on() || slot >= kSlots || !g_pools[slot] || !queued) return;
    uint64_t first = UINT64_MAX, last = 0;
    double part_ns = 0;
    for (uint32_t p = 0; p < kParts; p++) {
        if (!(queued >> p & 1)) continue;
        uint64_t t[2] = {};
        if (p_vkGetQueryPoolResults(vk_device(), g_pools[slot], 2 * p, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) !=
            VK_SUCCESS) {
            g_not_ready++;
            continue;
        }
        if (t[1] < t[0]) continue;
        part_ns += double(t[1] - t[0]) * g_period_ns;
        g_busy_ns += double(t[1] - t[0]) * g_period_ns, g_parts++;
        first = std::min(first, t[0]), last = std::max(last, t[1]);
        if (gpu_passes_on() && g_pass_pools[slot]) {
            const uint32_t n = g_pass_marks[slot][p];
            if (n > 0 && n < kPassPerPart) {
                uint64_t q[kPassPerPart] = {};
                if (p_vkGetQueryPoolResults(vk_device(), g_pass_pools[slot], p * kPassPerPart, n + 1,
                                            (n + 1) * 8, q, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                    for (uint32_t k = 0; k < n; k++) {
                        if (q[k + 1] < q[k]) continue;
                        auto& e = g_pass_totals[g_pass_labels[slot][p * kPassPerPart + k]];
                        e.first += double(q[k + 1] - q[k]) * g_period_ns / 1e6;
                        e.second++;
                    }
                }
            }
        }
    }
    if (replay) g_busy_replay_ns += part_ns;
    else g_busy_present_ns += part_ns;
    if (last > first) g_span_ns += double(last - first) * g_period_ns;
}

void gpu_busy_log(uint64_t frames) {
    if (!gpu_busy_on() || !frames) return;
    uint64_t clk = read_sysfs("/sys/class/kgsl/kgsl-3d0/gpuclk");
    uint64_t busy_pct = read_sysfs("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage");
    log("gpu busy: %.2f ms/frame (replay %.2f + present %.2f, %.1f parts/frame), span %.2f ms/frame, %llu not ready; "
        "clock %llu MHz, busy %llu%%",
        g_busy_ns / 1e6 / double(frames), g_busy_replay_ns / 1e6 / double(frames),
        g_busy_present_ns / 1e6 / double(frames), double(g_parts) / double(frames), g_span_ns / 1e6 / double(frames),
        (unsigned long long)g_not_ready, (unsigned long long)(clk / 1000000), (unsigned long long)busy_pct);
    g_busy_ns = g_span_ns = g_busy_replay_ns = g_busy_present_ns = 0, g_parts = g_not_ready = 0;
    if (!gpu_passes_on()) return;
    std::vector<std::pair<double, std::string>> v;
    double total = 0;
    for (auto& [label, e] : g_pass_totals) v.push_back({e.first, label}), total += e.first;
    std::sort(v.rbegin(), v.rend());
    log("gpu passes: %.2f ms/frame in all, %zu labels", total / double(frames), v.size());
    for (size_t k = 0; k < v.size() && k < 24; k++)
        log("gpu passes: %8.2f ms/frame  %s (%llu passes)", v[k].first / double(frames), v[k].second.c_str(),
            (unsigned long long)g_pass_totals[v[k].second].second);
    g_pass_totals.clear();
}

}  // namespace nx::nvn
