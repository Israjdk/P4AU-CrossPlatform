#include <cstdlib>
// Android host (NativeActivity): memory (mmap at fixed addresses), pthreads, the app's window (ANativeWindow),
// game controllers + touch, AAudio, the Vulkan loader and android surface, a signal crash handler and
// android_main. Game data lives in the app's external files dir (see docs/ANDROID.md):
//   <files>/analysis/{main,sdk}.bin   module images (tools/nso2bin.py)
//   <files>/extract/romfs/...         the RomFS
//   <files>/user/...                  saves
//   <files>/config.txt                optional: resolution=WxH
#include <aaudio/AAudio.h>
#include <android/api-level.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <malloc.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#if defined(NX_CUSTOM_DRIVER)
#include <adrenotools/driver.h>
#endif

#include <nx/game.h>
#include <nx/runtime.h>

#include "kernel.h"
#include "netplay/rewind.h"
#include "platform.h"
#include "inline_text.h"
#include "platform_android.h"
#if NX_NCE
#include "nce/nce.h"
#endif

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

namespace nx {
void boot();
}

namespace nx::plat {

namespace {
android_app* g_app = nullptr;
std::string g_root;
std::string g_internal_dir;  // ANativeActivity::internalDataPath (the imported GPU driver lives under it)
std::atomic<ANativeWindow*> g_window{nullptr};
std::atomic<uint64_t> g_window_gen{0};  // bumped for every new window
std::atomic<bool> g_visible{false};
}  // namespace

// ---- memory ---------------------------------------------------------------------------------------------------

bool reserve(uint64_t addr, uint64_t size) {
    void* p = mmap(reinterpret_cast<void*>(addr), size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return false;
    if (uint64_t(p) != addr) {  // old kernels ignore the flag and treat addr as a hint
        munmap(p, size);
        return false;
    }
    return true;
}

bool commit(uint64_t addr, uint64_t size) {
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
    return mprotect(reinterpret_cast<void*>(a), e - a, PROT_READ | PROT_WRITE) == 0;
}

void decommit(uint64_t addr, uint64_t size) {
    madvise(reinterpret_cast<void*>(addr), size, MADV_DONTNEED);
    mprotect(reinterpret_cast<void*>(addr), size, PROT_NONE);
}

// ---- threads and time -----------------------------------------------------------------------------------------

struct ThreadStart {
    ThreadFn fn;
    void* arg;
};

namespace {
thread_local uint64_t t_stack_ceiling = 0;  // a local of thread_entry: below this thread's TLS/TCB
}

static void* thread_entry(void* p) {
    volatile char anchor;
    t_stack_ceiling = reinterpret_cast<uint64_t>(&anchor) & ~uint64_t(15);
    // Only the frame-critical threads are pinned (frame_stats.cpp: the game main thread and the replay/present thread,
    // plus the display tick in hle_vi.cpp). Audio, movie, network and worker threads stay under the scheduler: on a
    // 2-big-core phone pinning every guest thread there made them contend with the frame threads themselves.
    ThreadStart s = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    s.fn(s.arg);
    return nullptr;
}

void start_thread(ThreadFn fn, void* arg, size_t stack_size) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack_size);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    pthread_create(&t, &a, thread_entry, new ThreadStart{fn, arg});
    pthread_attr_destroy(&a);
}

uint64_t thread_stack_top() { return t_stack_ceiling; }
void exit_thread() { pthread_exit(nullptr); }
void exit_process(int code) { _exit(code); }

// Not ANativeActivity_finish first: the launcher would come back in this process and die with it ("proc died without
// state saved" finishes it, and the home screen shows). Ending the process right away loses only the game's activity;
// the launcher below it was stopped with its state saved, so the system brings it back in a new process.
void leave_game() { _exit(0); }

void sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    timespec ts{time_t(ns / 1000000000), long(ns % 1000000000)};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

void wait_until_ns(uint64_t deadline_ns) {
    timespec ts{time_t(deadline_ns / 1000000000ull), long(deadline_ns % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
}

// Wonder's job system yields after every job item and in its barriers (svc YieldThread; DEBUG.md #44). NX_YIELD=spin:
// a short pause on the core instead of the scheduler (the main thread made ~52 voluntary context switches per frame
// in course, PHASE3.md B5); unset or sched: sched_yield, as before.
void yield() {
    static const bool spin = [] {
        const char* e = std::getenv("NX_YIELD");
        return e && std::strcmp(e, "spin") == 0;
    }();
    if (!spin) {
        sched_yield();
        return;
    }
#if defined(__aarch64__)
    for (int k = 0; k < 64; k++) asm volatile("yield" ::: "memory");
#else
    for (int k = 0; k < 64; k++) __builtin_ia32_pause();
#endif
}
void set_thread_name(const char* name) { pthread_setname_np(pthread_self(), name); }
int64_t current_thread_id() { return gettid(); }

// ---- sampling profiler (simpleperf is not always allowed on retail phones) ------------------------------------

namespace {
constexpr uint32_t kMaxSamples = 1u << 18;
constexpr int kFrames = 12;
struct Sample {
    int32_t tid;
    uint64_t guest_lr;
    uint64_t pc[kFrames];  // host pc, lr, then return addresses from the frame-pointer chain
};
std::atomic<uint32_t> g_nsamples{0};
Sample* g_samples = nullptr;
const int64_t* g_prof_tids = nullptr;
const uint64_t* const* g_prof_lr = nullptr;
size_t g_prof_count = 0;

void on_sample(int, siginfo_t*, void* uc) {
    uint32_t i = g_nsamples.fetch_add(1, std::memory_order_relaxed);
    if (i >= kMaxSamples) return;
    Sample& s = g_samples[i];
    const mcontext_t& m = static_cast<ucontext_t*>(uc)->uc_mcontext;
    s.tid = gettid();
    s.guest_lr = 0;
    for (size_t k = 0; k < g_prof_count; k++)
        if (g_prof_tids[k] == s.tid) s.guest_lr = *g_prof_lr[k];
    std::memset(s.pc, 0, sizeof s.pc);
#if defined(__aarch64__)
    s.pc[0] = m.pc;
    s.pc[1] = m.regs[30];
    // Frame records (fp -> [prev fp, lr]) on this thread's stack only: between sp and sp + 256 MiB, going up.
    uint64_t fp = m.regs[29], lo = m.sp, hi = m.sp + (256ull << 20);
    const int first = 2;
#else  // x86_64 (the emulator on a PC): rip, then rbp frame records ([prev rbp, return address])
    s.pc[0] = uint64_t(m.gregs[REG_RIP]);
    uint64_t fp = uint64_t(m.gregs[REG_RBP]), lo = uint64_t(m.gregs[REG_RSP]), hi = lo + (256ull << 20);
    const int first = 1;
#endif
    for (int k = first; k < kFrames && fp >= lo && fp < hi && (fp & 7) == 0; k++) {
        const uint64_t* rec = reinterpret_cast<const uint64_t*>(fp);
        s.pc[k] = rec[1];
        if (rec[0] <= fp) break;
        fp = rec[0];
    }
}
}  // namespace

bool profile(const int64_t* tids, const uint64_t* const* guest_lr, size_t count, int seconds, const std::string& path) {
    if (!g_samples) g_samples = new Sample[kMaxSamples];
    g_prof_tids = tids;
    g_prof_lr = guest_lr;
    g_prof_count = count;
    g_nsamples = 0;
    struct sigaction sa{};
    sa.sa_sigaction = on_sample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    std::vector<timer_t> timers;
    for (size_t k = 0; k < count; k++) {
        // The thread's CPU-time clock (Linux: MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED)).
        clockid_t clock = clockid_t((~uint32_t(tids[k]) << 3) | 6);
        sigevent sev{};
        sev.sigev_notify = SIGEV_THREAD_ID;
        sev.sigev_signo = SIGPROF;
        sev.sigev_notify_thread_id = int(tids[k]);
        timer_t t;
        if (timer_create(clock, &sev, &t) != 0) continue;
        itimerspec its{{0, 1'000'000}, {0, 1'000'000}};
        timer_settime(t, 0, &its, nullptr);
        timers.push_back(t);
    }
    sleep_ns(int64_t(seconds) * 1'000'000'000);
    for (timer_t t : timers) timer_delete(t);
    sleep_ns(10'000'000);
    g_prof_count = 0;
    uint32_t n = std::min(g_nsamples.load(), kMaxSamples);
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    Dl_info self{};
    dladdr(reinterpret_cast<void*>(&on_sample), &self);
    for (uint32_t i = 0; i < n; i++) {
        const Sample& s = g_samples[i];
        std::fprintf(f, "%d %llx", s.tid, (unsigned long long)s.guest_lr);
        for (int k = 0; k < kFrames && s.pc[k]; k++) {
            Dl_info d{};
            if (dladdr(reinterpret_cast<void*>(s.pc[k]), &d) && d.dli_fbase) {
                const char* name = d.dli_fbase == self.dli_fbase ? "self" : d.dli_fname;
                const char* slash = std::strrchr(name, '/');
                std::fprintf(f, " %s:%llx", slash ? slash + 1 : name,
                             (unsigned long long)(s.pc[k] - uint64_t(d.dli_fbase)));
            } else {
                std::fprintf(f, " ?:%llx", (unsigned long long)s.pc[k]);
            }
        }
        std::fputc('\n', f);
    }
    std::fclose(f);
    return true;
}

uint64_t monotonic_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

// ---- files and output -----------------------------------------------------------------------------------------

FILE* fopen_utf8(const std::string& path, const char* mode) { return std::fopen(path.c_str(), mode); }
int64_t ftell64(FILE* f) { return ftello(f); }
int fseek64(FILE* f, int64_t off, int origin) { return fseeko(f, off, origin); }
uint64_t read_at(FILE* f, int64_t off, void* buf, uint64_t size) {
    // A size that does not fit ssize_t (the game passes -1) reads nothing, as fread did (and the game expects).
    if (size > uint64_t(SSIZE_MAX)) return 0;
    int fd = fileno(f);
    uint64_t done = 0;
    while (done < size) {
        ssize_t n = pread(fd, static_cast<uint8_t*>(buf) + done, size_t(size - done), off + int64_t(done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += uint64_t(n);
    }
    return done;
}
bool make_dirs(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    return !ec;
}

void log_line(const char* line) { __android_log_write(ANDROID_LOG_INFO, nx::game::kInfo.id, line); }

std::string data_root() { return g_root; }

// The device's locale (Settings > System > Languages) as "es-MX".
std::string system_language() {
    if (!g_app || !g_app->config) return "";
    char lang[2] = {}, country[2] = {};
    AConfiguration_getLanguage(g_app->config, lang);
    AConfiguration_getCountry(g_app->config, country);
    if (!lang[0]) return "";
    std::string s(lang, lang[1] ? 2 : 1);
    if (country[0]) s += "-" + std::string(country, country[1] ? 2 : 1);
    return s;
}

std::string setting(const std::string& key) {
    std::ifstream f(g_root + "/config.txt");
    std::string line;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        auto eq = line.find('=');
        if (eq != std::string::npos && line.substr(0, eq) == key) return line.substr(eq + 1);
    }
    return {};
}

// ---- window ---------------------------------------------------------------------------------------------------

// The window handed out stays valid for good (we hold a reference): Android destroys the activity's window when
// the app goes to the background or the screen locks (APP_CMD_TERM_WINDOW), and until then we wait for one.
void* create_window() {
    ANativeWindow* w;
    while (!(w = g_window.load())) sleep_ns(10'000'000);
    ANativeWindow_acquire(w);
    return w;
}

void release_window(void* w) { ANativeWindow_release(static_cast<ANativeWindow*>(w)); }

uint64_t window_generation() { return g_window_gen; }

ANativeWindow* android_window() { return g_window.load(); }  // platform_android.h

bool window_minimized() { return !g_visible || !g_window; }

void toggle_fullscreen() {}
bool window_fullscreen() { return false; }

void screen_size(uint32_t& w, uint32_t& h) {
    ANativeWindow* win = static_cast<ANativeWindow*>(create_window());
    int32_t a = ANativeWindow_getWidth(win), b = ANativeWindow_getHeight(win);
    ANativeWindow_release(win);
    w = uint32_t(std::max(a, b));  // landscape
    h = uint32_t(std::min(a, b));
}

// The render size: resolution=WxH if set, else the screen's size times the render scale (render_scale=0.5..1, or
// the GPU's default), never taller than 1080 (the game's art is made for 720p/1080p; more only costs GPU time).
void window_size(uint32_t& w, uint32_t& h) {
    uint32_t sw = 0, sh = 0;
    screen_size(sw, sh);
    if (!sw || !sh) { w = 1280; h = 720; return; }

    std::string nr = setting("NX_RES");
    std::string res = setting("RESOLUTION");
    std::string r = setting("resolution");

    auto parse_target_h = [](const std::string& s) -> uint32_t {
        unsigned cw = 0, ch = 0;
        if (!s.empty() && std::sscanf(s.c_str(), "%ux%u", &cw, &ch) == 2 && ch) return ch;
        unsigned h = 0;
        char p = 0;
        if (!s.empty() && std::sscanf(s.c_str(), "%u%c", &h, &p) == 2 && p == 'p' && h >= 180) return h;
        if (!s.empty() && std::sscanf(s.c_str(), "%u", &h) == 1 && h >= 180) return h;
        return 0;
    };

    uint32_t target_h = parse_target_h(nr);
    if (!target_h) target_h = parse_target_h(res);
    if (!target_h) target_h = parse_target_h(r);
    if (!target_h) {
        std::string hh = setting("NX_HANDHELD");
        if (hh == "0") target_h = 1080;
        else if (hh == "1") target_h = 720;
    }

    if (target_h) {
        float scale = float(target_h) / float(sh);
        w = uint32_t(float(sw) * scale + 0.5f) & ~1u;
        h = target_h & ~1u;
        return;
    }
    std::string rs = setting("render_scale");
    float scale = rs.empty() ? default_render_scale() : std::strtof(rs.c_str(), nullptr);
    scale = std::clamp(scale, 0.25f, 1.0f);
    scale = std::min(scale, 1080.0f / float(sh));
    w = uint32_t(float(sw) * scale + 0.5f) & ~1u;
    h = uint32_t(float(sh) * scale + 0.5f) & ~1u;
}

// A GPU tier from the Vulkan device name (queried once, before the game starts its renderer): current Adreno 7xx
// and 8xx, Mali-G7xx and newer, Immortalis, Xclipse render at 1; Adreno 6xx at 0.85; anything older at 2/3
// (about 720p, the Switch's handheld resolution).
float default_render_scale() {
    static float scale = [] {
        auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_get_instance_proc_addr());
        if (!gipa) return 2.0f / 3;
        auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        VkInstance inst = VK_NULL_HANDLE;
        if (!create || create(&ci, nullptr, &inst) != VK_SUCCESS) return 2.0f / 3;
        auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices"));
        auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
        auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"));
        uint32_t n = 1;
        VkPhysicalDevice pd = VK_NULL_HANDLE;
        float s = 2.0f / 3;
        if (enumerate(inst, &n, &pd) >= 0 && n && pd) {
            VkPhysicalDeviceProperties p{};
            props(pd, &p);
            std::string name = p.deviceName;
            int adreno = 0, mali = 0;
            std::sscanf(name.c_str() + (name.find("Adreno") != std::string::npos ? name.find("Adreno") : name.size()),
                        "Adreno (TM) %d", &adreno);
            if (auto m = name.find("Mali-G"); m != std::string::npos) std::sscanf(name.c_str() + m, "Mali-G%d", &mali);
            if (adreno >= 700 || mali >= 710 || name.find("Immortalis") != std::string::npos ||
                name.find("Xclipse") != std::string::npos)
                s = 1.0f;
            else if (adreno >= 610 || mali >= 76)
                s = 0.85f;
            nx::log("gpu: %s -> default render scale %.2f", p.deviceName, s);
        }
        destroy(inst, nullptr);
        return s;
    }();
    return scale;
}

// ---- Vulkan ---------------------------------------------------------------------------------------------------

#if defined(NX_CUSTOM_DRIVER)
// A GPU driver the user imported (the launcher's "Import GPU driver", e.g. Mesa Turnip for Adreno), opened with
// libadrenotools in place of the system driver. <files>/gpu_driver/active.txt holds the driver's file name; without
// it, or with NX_SYSTEM_DRIVER=1 in config.txt, or if the driver fails to open, the system libvulkan.so is used.
void* open_custom_vulkan() {
    if (const char* e = getenv("NX_SYSTEM_DRIVER"); e && e[0] == '1') return nullptr;
    if (g_internal_dir.empty()) return nullptr;
    const std::string dir = g_internal_dir + "/gpu_driver/";
    std::string name;
    {
        std::ifstream f(dir + "active.txt");
        std::getline(f, name);
    }
    while (!name.empty() && (name.back() == '\r' || name.back() == '\n' || name.back() == ' ')) name.pop_back();
    if (name.empty()) return nullptr;
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&open_custom_vulkan), &info) || !info.dli_fname) return nullptr;
    std::string libdir = info.dli_fname;  // .../lib/arm64/libp4au.so: the hook libraries are next to it
    libdir = libdir.substr(0, libdir.rfind('/') + 1);
    nx::log("gpu driver: opening custom driver %s%s (hooks in %s)", dir.c_str(), name.c_str(), libdir.c_str());
    void* h = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL, ADRENOTOOLS_DRIVER_CUSTOM, nullptr, libdir.c_str(),
                                         dir.c_str(), name.c_str(), nullptr, nullptr);
    nx::log("gpu driver: %s", h ? "custom driver opened" : "failed, the system driver is used");
    return h;
}
#endif

void* vulkan_get_instance_proc_addr() {
    static void* gipa = []() -> void* {  // once: the custom driver is opened only once
        void* lib = nullptr;
#if defined(NX_CUSTOM_DRIVER)
        lib = open_custom_vulkan();
        if (lib && !dlsym(lib, "vkGetInstanceProcAddr")) lib = nullptr;
#endif
        if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        return lib ? dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
    }();
    return gipa;
}

const char* vulkan_surface_extension() { return VK_KHR_ANDROID_SURFACE_EXTENSION_NAME; }

int vulkan_create_surface(void* instance, void* native_window, uint64_t* surface, void* gipa) {
    ANativeWindow* win = static_cast<ANativeWindow*>(native_window);
    uint32_t rw = 0, rh = 0;
    window_size(rw, rh);
    if (win && rw && rh) {
        int32_t cur_w = ANativeWindow_getWidth(win), cur_h = ANativeWindow_getHeight(win);
        bool portrait = cur_w < cur_h;
        int32_t bw = int32_t(portrait ? std::min(rw, rh) : std::max(rw, rh));
        int32_t bh = int32_t(portrait ? std::max(rw, rh) : std::min(rw, rh));
        int r_geom = ANativeWindow_setBuffersGeometry(win, bw, bh, 0);
        nx::log("android: setBuffersGeometry %dx%d (screen %dx%d) -> %d", bw, bh, cur_w, cur_h, r_geom);
    }
    auto create = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipa)(
        static_cast<VkInstance>(instance), "vkCreateAndroidSurfaceKHR"));
    VkAndroidSurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    ci.window = win;
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create(static_cast<VkInstance>(instance), &ci, nullptr, &s);
    *surface = reinterpret_cast<uint64_t>(s);
    return r;
}

}  // namespace nx::plat

// ---- crash handler and entry ----------------------------------------------------------------------------------

namespace {

struct sigaction g_previous[32];  // the handlers before ours (debuggerd's)

void crash(int sig, siginfo_t* info, void* uc) {
    if (sig == SIGSEGV || sig == SIGBUS) {
        bool handled = nx::rollback::fault_handler(info->si_addr);          // rollback dirty-page traps
        handled = nx::plat::write_watch_fault(info->si_addr) || handled;    // write_watch.cpp
        if (handled) return;
    }
    nx::log("CRASH: signal %d, fault address %p", sig, info->si_addr);
#if NX_NCE
    // In the game's own code: its registers are in the signal's context, not in the thread's CPU.
    if (nx::self_thread()) {
        static nx::CPU fault;
        uint64_t pc = 0;
        if (nx::nce::guest_fault_context(uc, fault, pc)) {
            nx::log("  in guest code at %s, lr %s, sp %llx", nx::describe(pc).c_str(), nx::describe(fault.x[30]).c_str(),
                    (unsigned long long)fault.x[31]);
            for (int k = 0; k < 32; k += 4)
                nx::log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)fault.x[k],
                        (unsigned long long)fault.x[k + 1], (unsigned long long)fault.x[k + 2],
                        (unsigned long long)fault.x[k + 3]);
            nx::backtrace(fault);
        }
    }
#endif
    if (nx::self_thread()) {
        nx::CPU& c = nx::current_cpu();
        nx::log("  guest lr %s  sp %llx", nx::describe(c.x[30]).c_str(), (unsigned long long)c.x[31]);
        for (int k = 0; k < 32; k += 4)
            nx::log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)c.x[k],
                    (unsigned long long)c.x[k + 1], (unsigned long long)c.x[k + 2], (unsigned long long)c.x[k + 3]);
        nx::backtrace(c);
        nx::log_recent_files();
    }
    // Hand the signal to the previous handler, Android's debuggerd: it logs the host backtrace (a tombstone).
    const struct sigaction& prev = g_previous[sig];
    if (prev.sa_flags & SA_SIGINFO) {
        if (prev.sa_sigaction) prev.sa_sigaction(sig, info, uc);
    } else if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN && prev.sa_handler) {
        prev.sa_handler(sig);
    }
    _exit(128 + sig);
}

void game_thread(void*) {
    try {
        nx::boot();
    } catch (const nx::LongJmp& j) {
        nx::fatal("longjmp to buffer %llx with no setjmp frame", (unsigned long long)j.buf);
    } catch (const std::exception& e) {
        nx::fatal("host exception: %s", e.what());
    }
}

void request_immersive();  // below: runs on the UI thread

// The panel's refresh while the game shows (Android 11+): 60 Hz, the rate of our vsync event (hle_vi.cpp) and the
// most the game presents. A 90 Hz panel (Lenovo Tab M11) showed a 30 fps frame for 3 refreshes or, when a present
// landed next to a refresh, 2 or 4: uneven motion in films and cutscenes. NX_WINDOW_HZ=<hz>: another rate, 0: leave
// the panel's own.
void request_frame_rate(ANativeWindow* w) {
    // Android 12+: the switch even when it is not seamless (60 <-> 90 Hz on the Tab M11 is not: the plain request
    // was accepted and ignored); Android 11: the plain request.
    using SetFrameRate = int32_t (*)(ANativeWindow*, float, int8_t);
    using SetFrameRateStrategy = int32_t (*)(ANativeWindow*, float, int8_t, int8_t);
    static void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    static const auto set = reinterpret_cast<SetFrameRate>(lib ? dlsym(lib, "ANativeWindow_setFrameRate") : nullptr);
    static const auto set_always = reinterpret_cast<SetFrameRateStrategy>(
        lib ? dlsym(lib, "ANativeWindow_setFrameRateWithChangeStrategy") : nullptr);
    const char* e = getenv("NX_WINDOW_HZ");
    const float hz = e ? float(std::atof(e)) : 60.0f;
    if (!w || hz <= 0) return;
    if (!set && !set_always) return nx::log("android: no ANativeWindow_setFrameRate (Android 10 or older): the panel's own rate");
    int32_t r = set_always ? set_always(w, hz, 1 /* COMPATIBILITY_FIXED_SOURCE */, 1 /* CHANGE_FRAME_RATE_ALWAYS */)
                           : set(w, hz, 1);
    nx::log("android: window frame rate %.0f Hz requested (%d%s)", double(hz), int(r), set_always ? ", even if not seamless" : "");
}

void on_cmd(android_app* app, int32_t cmd) {
    using namespace nx::plat;
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            g_window = app->window;
            g_window_gen++;
            g_visible = true;
            request_frame_rate(app->window);
            request_immersive();
            break;
        case APP_CMD_TERM_WINDOW:  // the window goes away once this returns
            g_window = nullptr;
            g_visible = false;
            break;
        case APP_CMD_GAINED_FOCUS:
            g_visible = g_window != nullptr;
            request_immersive();  // bars shown by a swipe hide again
            break;
        case APP_CMD_LOST_FOCUS:
            break;
        case APP_CMD_PAUSE:  // home, app switcher, screen off: the game holds (no window), so does its sound
            audio_pause(true);
            break;
        case APP_CMD_RESUME:
            audio_pause(false);
            break;
    }
}

}  // namespace

// ---- immersive mode: the status and navigation bars hidden (a swipe from an edge shows them for a moment) --------
// Only the UI thread may touch the window's views; android_main runs on another. Our ANativeActivity_onCreate (on
// the UI thread) registers a pipe with the UI thread's looper: writing a byte to it runs the request there.

extern "C" void glue_ANativeActivity_onCreate(ANativeActivity* activity, void* saved, size_t size);

namespace {

ANativeActivity* g_activity = nullptr;
int g_ui_pipe[2] = {-1, -1};

void hide_system_bars(JNIEnv* env, jobject activity) {
    jclass act = env->GetObjectClass(activity);
    jobject window = env->CallObjectMethod(activity, env->GetMethodID(act, "getWindow", "()Landroid/view/Window;"));
    if (env->ExceptionCheck() || !window) {
        env->ExceptionClear();
        return;
    }
    jclass winc = env->GetObjectClass(window);
    bool hid = false;
    // InsetsController.setSystemBarsBehavior() was added in API 30; some Android 10 (API 29) ROMs expose an internal
    // getInsetsController() without that method, causing NoSuchMethodError / CheckJNI abort if called unconditionally.
    if (android_get_device_api_level() >= 30) {
        jmethodID get_ctl = env->GetMethodID(winc, "getInsetsController", "()Landroid/view/WindowInsetsController;");
        if (env->ExceptionCheck()) env->ExceptionClear(), get_ctl = nullptr;
        jobject ctl = get_ctl ? env->CallObjectMethod(window, get_ctl) : nullptr;
        if (env->ExceptionCheck()) env->ExceptionClear(), ctl = nullptr;
        if (ctl) {  // Android 11+
            jclass cc = env->GetObjectClass(ctl);
            jclass types = env->FindClass("android/view/WindowInsets$Type");
            jmethodID sys_bars = types ? env->GetStaticMethodID(types, "systemBars", "()I") : nullptr;
            jmethodID set_beh = cc ? env->GetMethodID(cc, "setSystemBarsBehavior", "(I)V") : nullptr;
            jmethodID hide = cc ? env->GetMethodID(cc, "hide", "(I)V") : nullptr;
            if (!env->ExceptionCheck() && types && sys_bars && set_beh && hide) {
                jint bars = env->CallStaticIntMethod(types, sys_bars);
                env->CallVoidMethod(ctl, set_beh, 2);  // show transient by swipe
                env->CallVoidMethod(ctl, hide, bars);
                if (!env->ExceptionCheck()) hid = true;
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
        }
    }
    if (!hid) {  // Android 10: immersive sticky | hide navigation | fullscreen | layout stable/hide navigation/fullscreen
        jmethodID get_decor = env->GetMethodID(winc, "getDecorView", "()Landroid/view/View;");
        jobject decor = get_decor && !env->ExceptionCheck() ? env->CallObjectMethod(window, get_decor) : nullptr;
        if (decor && !env->ExceptionCheck()) {
            jmethodID set_vis = env->GetMethodID(env->GetObjectClass(decor), "setSystemUiVisibility", "(I)V");
            if (set_vis && !env->ExceptionCheck()) env->CallVoidMethod(decor, set_vis, 0x1706);
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
}

int on_ui_request(int fd, int, void*) {
    char buf[16];
    while (read(fd, buf, sizeof buf) > 0) {
    }
    if (g_activity) hide_system_bars(g_activity->env, g_activity->clazz);
    return 1;
}

void request_immersive() {
    char c = 1;
    if (g_ui_pipe[1] >= 0) (void)write(g_ui_pipe[1], &c, 1);
}

}  // namespace

namespace nx::plat {
// ---- native text prompt (nn::swkbd::ShowKeyboard HLE): Android EditText + soft keyboard ------------------------
bool text_input(const std::string& title, const std::string& hint, const std::string& initial, int max_len,
                bool password, std::string& out) {
    if (const char* e = std::getenv("NX_SWKBD_TEXT")) {
        out = e;
        return true;
    }
    if (const char* e = std::getenv("NX_SWKBD_CANCEL"); e && *e == '1') return false;
    if (!g_activity || !g_activity->vm || !g_activity->clazz) return false;
    JavaVM* vm = g_activity->vm;
    JNIEnv* env = nullptr;
    bool attached = false;
    jint st = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return false;
        attached = true;
    } else if (st != JNI_OK || !env) {
        return false;
    }
    static std::atomic<long> next_id{1};
    const long id = next_id.fetch_add(1);
    bool ok = false;
    std::string result;
    // FindClass on a native-attached thread uses the bootstrap loader, so resolve the app class through the
    // Activity's own class loader (the APK classes live in the app loader).
    jclass cls = nullptr;
    jclass act_cls = env->GetObjectClass(g_activity->clazz);
    if (act_cls) {
        jmethodID get_cl = env->GetMethodID(act_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
        jobject loader = get_cl ? env->CallObjectMethod(g_activity->clazz, get_cl) : nullptr;
        if (loader && !env->ExceptionCheck()) {
            jclass loader_cls = env->GetObjectClass(loader);
            jmethodID load_cls = loader_cls
                    ? env->GetMethodID(loader_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : nullptr;
            if (load_cls) {
                jstring name = env->NewStringUTF("io.github.p4aurecomp.TextInput");
                cls = static_cast<jclass>(env->CallObjectMethod(loader, load_cls, name));
                env->DeleteLocalRef(name);
            }
            if (loader_cls) env->DeleteLocalRef(loader_cls);
            env->DeleteLocalRef(loader);
        }
        env->DeleteLocalRef(act_cls);
    }
    jmethodID show = nullptr, is_done = nullptr, res_ok = nullptr, res_text = nullptr;
    if (cls) {
        show = env->GetStaticMethodID(cls, "show",
                "(Landroid/app/Activity;JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;IZ)V");
        is_done = env->GetStaticMethodID(cls, "isDone", "(J)Z");
        res_ok = env->GetStaticMethodID(cls, "resultOk", "()Z");
        res_text = env->GetStaticMethodID(cls, "resultText", "()Ljava/lang/String;");
    }
    if (!cls || !show || !is_done || !res_ok || !res_text || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (cls) env->DeleteLocalRef(cls);
        if (attached) vm->DetachCurrentThread();
        return false;
    }
    jstring jt = env->NewStringUTF(title.c_str());
    jstring jh = env->NewStringUTF(hint.c_str());
    jstring ji = env->NewStringUTF(initial.c_str());
    env->CallStaticVoidMethod(cls, show, g_activity->clazz, static_cast<jlong>(id), jt, jh, ji,
                              static_cast<jint>(max_len), static_cast<jboolean>(password));
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(jt);
    env->DeleteLocalRef(jh);
    env->DeleteLocalRef(ji);
    bool done = false;
    for (int guard = 0; guard < 60 * 120; guard++) {  // up to ~2 min waiting for the dialog
        sleep_ns(16'000'000);
        done = env->CallStaticBooleanMethod(cls, is_done, static_cast<jlong>(id));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            done = false;
            break;
        }
        if (done) break;
    }
    if (done) {
        ok = env->CallStaticBooleanMethod(cls, res_ok);
        if (env->ExceptionCheck()) { env->ExceptionClear(); ok = false; }
        if (ok) {
            auto js = static_cast<jstring>(env->CallStaticObjectMethod(cls, res_text));
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                ok = false;
            } else if (js) {
                const char* ch = env->GetStringUTFChars(js, nullptr);
                if (ch) {
                    result = ch;
                    env->ReleaseStringUTFChars(js, ch);
                }
                env->DeleteLocalRef(js);
            }
        }
    }
    env->DeleteLocalRef(cls);
    if (attached) vm->DetachCurrentThread();
    if (ok) {
        out = result;
        request_immersive();
    }
    return ok;
}

namespace {
jclass load_text_input_class(JNIEnv* env, jobject activity) {
    if (!env || !activity) return nullptr;
    jclass act_cls = env->GetObjectClass(activity);
    if (!act_cls) { if (env->ExceptionCheck()) env->ExceptionClear(); return nullptr; }
    jmethodID get_cl = env->GetMethodID(act_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = get_cl ? env->CallObjectMethod(activity, get_cl) : nullptr;
    jclass cls = nullptr;
    if (loader && !env->ExceptionCheck()) {
        jclass loader_cls = env->GetObjectClass(loader);
        jmethodID load_cls = loader_cls
                ? env->GetMethodID(loader_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : nullptr;
        if (load_cls) {
            jstring name = env->NewStringUTF("io.github.p4aurecomp.TextInput");
            cls = static_cast<jclass>(env->CallObjectMethod(loader, load_cls, name));
            env->DeleteLocalRef(name);
        }
        if (loader_cls) env->DeleteLocalRef(loader_cls);
        env->DeleteLocalRef(loader);
    }
    env->DeleteLocalRef(act_cls);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return nullptr; }
    return cls;
}

std::atomic<bool> g_overlay_on{false};
std::atomic<long> g_overlay_next{1};
std::atomic<int> g_overlay_del_pending{0};
std::mutex g_overlay_set_m;
std::string g_overlay_set_text;
bool g_overlay_set_pending = false;
std::thread g_overlay_thread;
}  // namespace

void text_overlay_android_delete() { g_overlay_del_pending.fetch_add(1, std::memory_order_relaxed); }

void text_overlay_android_set_text(const std::string& text) {
    std::lock_guard lk(g_overlay_set_m);
    g_overlay_set_text = text;
    g_overlay_set_pending = true;
}

bool text_overlay_platform_begin(const std::string& title, const std::string& hint, const std::string& initial,
                                 int max_len, bool password) {
    if (!g_activity || !g_activity->vm || !g_activity->clazz) return false;
    if (g_overlay_on.exchange(true)) return false;
    JavaVM* vm = g_activity->vm;
    JNIEnv* env = nullptr;
    bool attached = false;
    jint st = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
            g_overlay_on = false;
            return false;
        }
        attached = true;
    } else if (st != JNI_OK || !env) {
        g_overlay_on = false;
        return false;
    }
    jclass cls = load_text_input_class(env, g_activity->clazz);
    jmethodID show = cls ? env->GetStaticMethodID(cls, "showOverlay",
            "(Landroid/app/Activity;JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;IZ)V") : nullptr;
    if (!cls || !show || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (cls) env->DeleteLocalRef(cls);
        if (attached) vm->DetachCurrentThread();
        g_overlay_on = false;
        return false;
    }
    const long id = g_overlay_next.fetch_add(1);
    jstring jt = env->NewStringUTF(title.c_str());
    jstring jh = env->NewStringUTF(hint.c_str());
    jstring ji = env->NewStringUTF(initial.c_str());
    env->CallStaticVoidMethod(cls, show, g_activity->clazz, static_cast<jlong>(id), jt, jh, ji,
                              static_cast<jint>(max_len), static_cast<jboolean>(password));
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(jt);
    env->DeleteLocalRef(jh);
    env->DeleteLocalRef(ji);
    env->DeleteLocalRef(cls);
    if (attached) vm->DetachCurrentThread();
    if (g_overlay_thread.joinable()) g_overlay_thread.join();
    g_overlay_thread = std::thread([vm, id, initial] {
        JNIEnv* e = nullptr;
        bool att = false;
        jint st2 = vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6);
        if (st2 == JNI_EDETACHED) {
            if (vm->AttachCurrentThread(&e, nullptr) != JNI_OK || !e) {
                g_overlay_on = false;
                return;
            }
            att = true;
        } else if (st2 != JNI_OK || !e) {
            g_overlay_on = false;
            return;
        }
        ANativeActivity* act = g_activity;
        jclass c = (act && act->clazz) ? load_text_input_class(e, act->clazz) : nullptr;
        if (!c) {
            g_overlay_on = false;
            if (att) vm->DetachCurrentThread();
            return;
        }
        jmethodID text_m = e->GetStaticMethodID(c, "overlayText", "(J)Ljava/lang/String;");
        jmethodID sub_m = e->GetStaticMethodID(c, "overlaySubmit", "(J)Z");
        jmethodID can_m = e->GetStaticMethodID(c, "overlayCancel", "(J)Z");
        jmethodID del_m = e->GetStaticMethodID(c, "overlayBackspace", "(J)V");
        jmethodID set_m = e->GetStaticMethodID(c, "overlaySetText", "(JLjava/lang/String;)V");
        jmethodID hide_m = e->GetStaticMethodID(c, "hideOverlay", "(J)V");
        if (e->ExceptionCheck()) e->ExceptionClear();
        std::string last = initial;
        while (g_overlay_on.load() && text_m && sub_m && can_m) {
            int pending_del = g_overlay_del_pending.exchange(0, std::memory_order_relaxed);
            while (pending_del-- > 0 && del_m) {
                e->CallStaticVoidMethod(c, del_m, static_cast<jlong>(id));
                if (e->ExceptionCheck()) e->ExceptionClear();
            }
            std::string pending_text;
            bool has_pending_text = false;
            {
                std::lock_guard lk(g_overlay_set_m);
                if (g_overlay_set_pending) {
                    pending_text = g_overlay_set_text;
                    g_overlay_set_pending = false;
                    has_pending_text = true;
                }
            }
            if (has_pending_text && set_m) {
                jstring js = e->NewStringUTF(pending_text.c_str());
                e->CallStaticVoidMethod(c, set_m, static_cast<jlong>(id), js);
                if (e->ExceptionCheck()) e->ExceptionClear();
                if (js) e->DeleteLocalRef(js);
                last = pending_text;
            }
            jobject obj = e->CallStaticObjectMethod(c, text_m, static_cast<jlong>(id));
            if (e->ExceptionCheck()) {
                e->ExceptionClear();
            } else if (obj) {
                const char* ch = e->GetStringUTFChars(static_cast<jstring>(obj), nullptr);
                if (ch) {
                    std::string s(ch);
                    e->ReleaseStringUTFChars(static_cast<jstring>(obj), ch);
                    if (s != last) {
                        last = s;
                        nx::inline_text::set_text(s);
                    }
                }
                e->DeleteLocalRef(obj);
            }
            if (e->CallStaticBooleanMethod(c, sub_m, static_cast<jlong>(id))) {
                if (e->ExceptionCheck()) e->ExceptionClear();
                nx::inline_text::submit();
                break;
            }
            if (e->ExceptionCheck()) e->ExceptionClear();
            if (e->CallStaticBooleanMethod(c, can_m, static_cast<jlong>(id))) {
                if (e->ExceptionCheck()) e->ExceptionClear();
                nx::inline_text::cancel();
                break;
            }
            if (e->ExceptionCheck()) e->ExceptionClear();
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        if (hide_m) e->CallStaticVoidMethod(c, hide_m, static_cast<jlong>(id));
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(c);
        g_overlay_on = false;
        if (att) vm->DetachCurrentThread();
    });
    return true;
}

void text_overlay_platform_end() {
    g_overlay_on = false;
    if (g_overlay_thread.joinable()) g_overlay_thread.join();
}
}  // namespace nx::plat

// Frames presented so far, for the launcher's FPS counter (GameActivity.nativeFrames, in the game's own process).
extern "C" JNIEXPORT jlong JNICALL Java_io_github_belmantegu_wonderrecomp_GameActivity_nativeFrames(JNIEnv*, jclass) {
    return jlong(nx::g_frame.load());
}

extern "C" JNIEXPORT void ANativeActivity_onCreate(ANativeActivity* activity, void* saved, size_t size) {
    g_activity = activity;
    if (activity->internalDataPath) nx::plat::g_internal_dir = activity->internalDataPath;
    if (g_ui_pipe[0] < 0 && pipe2(g_ui_pipe, O_NONBLOCK | O_CLOEXEC) == 0)
        ALooper_addFd(ALooper_forThread(), g_ui_pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_ui_request, nullptr);
    glue_ANativeActivity_onCreate(activity, saved, size);
}

// All-files access (Android 11+): needed to read Internal storage/<game title>. Asks for it by opening the system page.
static bool has_all_files_access(android_app* app) {
    if (!app || !app->activity || !app->activity->vm) return true;
    JNIEnv* env = nullptr;
    if (app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return true;
    jclass envc = env->FindClass("android/os/Environment");
    if (!envc) { if (env->ExceptionCheck()) env->ExceptionClear(); return true; }
    jmethodID m = env->GetStaticMethodID(envc, "isExternalStorageManager", "()Z");
    bool ok = m && env->CallStaticBooleanMethod(envc, m);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return ok;
}

static void request_all_files_access(android_app* app) {
    if (!app || !app->activity || !app->activity->vm) return;
    JNIEnv* env = nullptr;
    if (app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return;
    // The installed package (a test build may be renamed: android/build_apk.ps1 -TestPackage).
    jclass actc = env->GetObjectClass(app->activity->clazz);
    if (!actc) { if (env->ExceptionCheck()) env->ExceptionClear(); return; }
    jmethodID get_pkg = env->GetMethodID(actc, "getPackageName", "()Ljava/lang/String;");
    auto pkg = get_pkg ? static_cast<jstring>(env->CallObjectMethod(app->activity->clazz, get_pkg)) : nullptr;
    const char* pkg_chars = pkg ? env->GetStringUTFChars(pkg, nullptr) : nullptr;
    const std::string name = pkg_chars ? pkg_chars : nx::game::kInfo.android_package;
    if (pkg_chars) env->ReleaseStringUTFChars(pkg, pkg_chars);
    jclass uric = env->FindClass("android/net/Uri");
    if (!uric) { if (env->ExceptionCheck()) env->ExceptionClear(); return; }
    jobject uri = env->CallStaticObjectMethod(uric, env->GetStaticMethodID(uric, "parse", "(Ljava/lang/String;)Landroid/net/Uri;"),
                                              env->NewStringUTF(("package:" + name).c_str()));
    jclass intentc = env->FindClass("android/content/Intent");
    if (!intentc) { if (env->ExceptionCheck()) env->ExceptionClear(); return; }
    jobject intent = env->NewObject(intentc, env->GetMethodID(intentc, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V"),
                                    env->NewStringUTF("android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION"), uri);
    env->CallVoidMethod(app->activity->clazz, env->GetMethodID(actc, "startActivity", "(Landroid/content/Intent;)V"), intent);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

#if NX_NCE
static const char* const kDataProbe = "/exefs/main";  // native execution: the player's own exefs
#else
static const char* const kDataProbe = "/analysis/main.bin";
#endif
static bool has_data(const std::string& root) { return access((root + kDataProbe).c_str(), R_OK) == 0; }

extern "C" void android_main(android_app* app) {
    using namespace nx::plat;
    g_app = app;
    // Game data: Internal storage/<game title> (put there by the player, needs all-files access) or the app's own
    // external files folder (adb push).
    // The folder picked on the home screen (games/<game>/java Home.java writes <files>/data_root.txt) comes first.
    std::string chosen;
    if (app && app->activity && app->activity->internalDataPath) {
        std::ifstream f(std::string(app->activity->internalDataPath) + "/data_root.txt");
        std::getline(f, chosen);
        while (!chosen.empty() && (chosen.back() == '\r' || chosen.back() == '\n' || chosen.back() == ' ')) chosen.pop_back();
    }
    const std::string shared = !chosen.empty() ? chosen : std::string("/storage/emulated/0/") + nx::game::kInfo.title;
    const std::string own = (app && app->activity && app->activity->externalDataPath) ? app->activity->externalDataPath : shared;
    const bool has_image = (std::getenv("NX_GAME_FD") && *std::getenv("NX_GAME_FD")) ||
                           (std::getenv("NX_GAME_NSP") && *std::getenv("NX_GAME_NSP"));
    if (!has_image && !has_data(own) && !has_all_files_access(app)) {
        request_all_files_access(app);
        while (!has_all_files_access(app)) {  // keep the app responsive until the switch is turned on
            int events;
            android_poll_source* src;
            while (ALooper_pollOnce(100, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0) {
                if (src) src->process(app, src);
                if (app->destroyRequested) _exit(0);
            }
        }
    }
    // The picked folder wins over the app's own one; else the own one (adb push), else Internal storage/<title>.
    g_root = !chosen.empty() && has_data(chosen) ? chosen : has_data(own) ? own : shared;
    // config.txt's NX_* lines become environment variables (the NVN layer reads its switches with getenv), without
    // overriding a variable already set. Android defaults: handheld (720p, the lighter GPU load).
    {
        unsetenv("NX_STRETCH");
        std::ifstream f(g_root + "/config.txt");
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            auto eq = line.find('=');
            if (line.rfind("NX_", 0) == 0 && eq != std::string::npos) {
                const std::string key = line.substr(0, eq);
                const std::string value = line.substr(eq + 1);
                // Launcher and NativeActivity share a process: update stretch even if a previous launch set it to "1".
                setenv(key.c_str(), value.c_str(), key == "NX_STRETCH" ? 1 : 0);
            }
        }
        // NX_HANDHELD=0 in config.txt (the launcher's TV mode): docked, 1080p. svc_am.cpp tests only whether the variable
        // exists, so "0" must remove it.
        if (const char* h = getenv("NX_HANDHELD"); h && h[0] == '0')
            unsetenv("NX_HANDHELD");
        else
            setenv("NX_HANDHELD", "1", 0);
    }
    // The heap (scudo) zero-fills every allocation and gives freed pages back at once by default: in the replay, a
    // memset under each allocation and madvise churn (docs/nvn/android-perf/PLAN.md, phase 2). Keep zero-fill on by
    // default: the game's Story/Training paths read zero-initialized heap fields (with stale heap bytes they crash in
    // the text/container lookup). Delayed page release is kept. NX_MALLOC_TUNE=0: system defaults; =1: old tuning
    // (zero-fill off) for experiments.
    if (const char* e = getenv("NX_MALLOC_TUNE"); !(e && e[0] == '0')) {
        const bool zero_off = e && e[0] == '1';
        int zero = mallopt(M_BIONIC_ZERO_INIT, zero_off ? 0 : 1), decay = mallopt(M_DECAY_TIME, 1);
        nx::log("heap: zero-fill %s (%d), page release delayed (%d)", zero_off ? "off" : "on", zero, decay);
    }
    start_memory_guard();
    gpu_turbo();
    app->onAppCmd = on_cmd;
    app->onInputEvent = on_input;
    android_input_start(app);
    // NX_SHOW_WHEN_LOCKED=1 (unattended test runs, tools/wonder_phone_course.sh): shown over the lock screen and turning
    // the screen on, as an alarm app; the phone itself stays locked.
    uint32_t flags = AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN;
    if (const char* e = getenv("NX_SHOW_WHEN_LOCKED"); e && e[0] == '1')
        flags |= AWINDOW_FLAG_SHOW_WHEN_LOCKED | AWINDOW_FLAG_TURN_SCREEN_ON;
    if (app && app->activity)
        ANativeActivity_setWindowFlags(app->activity, flags, 0);

    struct sigaction sa{};
    sa.sa_sigaction = crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(s, &sa, &g_previous[s]);

    nx::log("%s (Switch recomp) on Android, data at %s (own folder %s: %s)", nx::game::kInfo.title, g_root.c_str(),
            own.c_str(), has_data(own) ? "has the data" : kDataProbe + 1);
    static bool started = false;
    for (;;) {
        int events;
        android_poll_source* src;
        while (ALooper_pollOnce(started ? 0 : 50, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0) {
            if (src) src->process(app, src);
            if (app->destroyRequested) _exit(0);
        }
        if (!started && g_window) {
            started = true;
            start_thread(game_thread, nullptr, 256ull << 20);  // the guest main thread; deep host recursion
        }
        if (started) sleep_ns(2'000'000);
    }
}
