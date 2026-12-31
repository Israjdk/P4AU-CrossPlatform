// Linux host (x86-64): memory (mmap at fixed addresses), pthreads, an SDL3 window with an SDL-made Vulkan surface
// (X11 or Wayland, whichever SDL picked), SDL3 gamepad + keyboard, SDL3 audio, a signal crash handler and main.
//
// Same shape as platform_mac.cpp: main() starts the game (nx::boot) on its own thread and then runs the SDL event
// loop. Anything that touches the window (creating it, its Vulkan surface) is done on the main thread; the game's
// threads ask for it and wait. Input is sampled on the main thread into a snapshot read_pad() copies.
//
// Data: NX_DATA_ROOT or games/<game>'s pc_data_root ("private/<game>"): analysis/{main,sdk}.bin, extract/romfs, user/.
// Settings: NX_<KEY> environment variables, as on Windows and macOS.
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <cstdio>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <nx/game.h>
#include <nx/runtime.h>

#include "game_presence.h"
#include "kernel.h"
#include "netplay/red.h"
#include "netplay/rewind.h"
#include "platform.h"
#include "controller_icons.h"
#include "debug_menu.h"
#include "keymap.h"
#include "inline_text.h"

namespace nx {
void boot();
}

namespace nx::plat {

namespace {

pthread_t g_main_thread;

// Work for the main thread (window creation, surfaces), run between event polls.
std::mutex g_main_lock;
std::deque<std::function<void()>> g_main_work;

void run_on_main(std::function<void()> fn) {
    if (pthread_equal(pthread_self(), g_main_thread)) {
        fn();
        return;
    }
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    {
        std::lock_guard lk(g_main_lock);
        g_main_work.push_back([&] {
            fn();
            std::lock_guard l2(m);
            done = true;
            cv.notify_one();
        });
    }
    std::unique_lock lk(m);
    cv.wait(lk, [&] { return done; });
}

SDL_Window* g_window = nullptr;
std::atomic<bool> g_minimized{false};
std::atomic<uint32_t> g_pixel_w{0}, g_pixel_h{0};

// Raw hardware snapshot, updated by the main thread's sampling loop only.
// Player 0 = keyboard 1 + gamepad 1; player 1 = gamepad 2.
std::mutex g_raw_lock;
PadState g_raw_pad[2] = {};

}  // namespace

// ---- memory ---------------------------------------------------------------------------------------------------

bool reserve(uint64_t addr, uint64_t size) {
    void* p = mmap(reinterpret_cast<void*>(addr), size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return false;
    if (uint64_t(p) != addr) {  // kernels before 4.17 take MAP_FIXED_NOREPLACE as a hint
        munmap(p, size);
        return false;
    }
    return true;
}

bool commit(uint64_t addr, uint64_t size) {
    uint64_t page = uint64_t(getpagesize()) - 1;
    uint64_t a = addr & ~page, e = (addr + size + page) & ~page;
    return mprotect(reinterpret_cast<void*>(a), e - a, PROT_READ | PROT_WRITE) == 0;
}

// As on macOS: only whole host pages are released (MADV_DONTNEED gives zero pages back on the next touch); the freed
// part of a page shared with live data is zeroed instead. With 4 KiB host pages that is the guest's own granule.
void decommit(uint64_t addr, uint64_t size) {
    uint64_t page = uint64_t(getpagesize());
    uint64_t lo = (addr + page - 1) & ~(page - 1), hi = (addr + size) & ~(page - 1);
    if (lo >= hi) {
        std::memset(reinterpret_cast<void*>(addr), 0, size);
        return;
    }
    if (addr < lo) std::memset(reinterpret_cast<void*>(addr), 0, lo - addr);
    if (hi < addr + size) std::memset(reinterpret_cast<void*>(hi), 0, addr + size - hi);
    madvise(reinterpret_cast<void*>(lo), hi - lo, MADV_DONTNEED);
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_NONE);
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
    ThreadStart s = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    s.fn(s.arg);
    return nullptr;
}

uint64_t thread_stack_top() { return t_stack_ceiling; }

void start_thread(ThreadFn fn, void* arg, size_t stack_size) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    size_t page = size_t(getpagesize()) - 1;
    pthread_attr_setstacksize(&a, std::max<size_t>((stack_size + page) & ~page, PTHREAD_STACK_MIN));
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    pthread_create(&t, &a, thread_entry, new ThreadStart{fn, arg});
    pthread_attr_destroy(&a);
}

void exit_thread() { pthread_exit(nullptr); }
void exit_process(int code) {
    std::fflush(nullptr);
    _exit(code);
}

void sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    timespec ts{time_t(ns / 1000000000), long(ns % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, &ts) == EINTR) {
    }
}

void wait_until_ns(uint64_t deadline_ns) {
    timespec ts{time_t(deadline_ns / 1000000000ull), long(deadline_ns % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
}

void yield() { sched_yield(); }

void set_thread_name(const char* name) {
    char n[16];  // the kernel keeps 15 characters
    std::snprintf(n, sizeof n, "%s", name);
    pthread_setname_np(pthread_self(), n);
}

int64_t current_thread_id() { return int64_t(syscall(SYS_gettid)); }

bool profile(const int64_t*, const uint64_t* const*, size_t, int, const std::string&) { return false; }  // use perf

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
    if (size > uint64_t(SSIZE_MAX)) return 0;  // the game passes -1 as "everything": fread read nothing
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

void log_line(const char* line) { std::fprintf(stderr, "%s\n", line); }

std::string data_root() {
    const char* r = std::getenv("NX_DATA_ROOT");
    return r ? r : nx::game::kInfo.pc_data_root;
}

std::string setting(const std::string& key) {
    std::string env = "NX_";
    for (char ch : key) env += char(std::toupper(static_cast<unsigned char>(ch)));
    const char* v = std::getenv(env.c_str());
    return v ? v : "";
}

// LANG ("es_MX.UTF-8") as "es-MX".
std::string system_language() {
    const char* l = std::getenv("LANG");
    std::string s = l ? l : "";
    s = s.substr(0, s.find_first_of(".@"));
    for (char& ch : s)
        if (ch == '_') ch = '-';
    return s == "C" || s == "POSIX" ? "" : s;
}

// ---- window ---------------------------------------------------------------------------------------------------

bool headless() {
    static const bool on = std::getenv("NX_HEADLESS") != nullptr;
    return on;
}

void* create_window() {
    run_on_main([] {
        if (g_window) return;
        int w = 1280, h = 720;
        std::string r = setting("resolution");
        if (!r.empty()) std::sscanf(r.c_str(), "%dx%d", &w, &h);
        g_window = SDL_CreateWindow(nx::game::kInfo.title, w, h,
                                    SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_VULKAN |
                                        (headless() ? SDL_WINDOW_HIDDEN : 0));
        if (!g_window) {
            log_line(SDL_GetError());
            return;
        }
        if (!headless()) {
            SDL_RaiseWindow(g_window);
            if (setting("fullscreen") == "1") SDL_SetWindowFullscreen(g_window, true);
        }
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(g_window, &pw, &ph);
        g_pixel_w = uint32_t(pw), g_pixel_h = uint32_t(ph);
    });
    return g_window;  // the Vulkan surface is made from it (on the main thread, vulkan_create_surface)
}

void release_window(void*) {}
uint64_t window_generation() { return 1; }
bool window_minimized() { return g_minimized; }

void window_size(uint32_t& w, uint32_t& h) {
    w = g_pixel_w;
    h = g_pixel_h;
}

void screen_size(uint32_t& w, uint32_t& h) { window_size(w, h); }

void toggle_fullscreen() {
    if (!g_window) return;
    const bool on = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(g_window, !on);
}

bool window_fullscreen() {
    return g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN) != 0;
}
float default_render_scale() { return 1.0f; }

// ---- input: first SDL gamepad + keyboard (sampled on the main thread) -----------------------------------------

// 0 Nintendo pad, 1 Xbox/PC, 2 PlayStation, 3 keyboard (default on PC when no controller is connected).
static std::atomic<int> g_pad_layout{3};

int controller_layout() {
    const int o = controller_layout_override();
    return o >= 0 ? o : g_pad_layout.load(std::memory_order_relaxed);
}

static SDL_Gamepad* pad1 = nullptr;
static SDL_Gamepad* pad2 = nullptr;

// Keyboard edge tracking: remember which scancodes were down the previous frame,
// so we can report buttons_edge (just-pressed this frame) for fighting-game commands.
static uint8_t kbd_prev_p1[SDL_SCANCODE_COUNT] = {};
static bool g_slot_present[2] = {true, false};

static uint32_t gamepad_tokens(SDL_Gamepad* pad) {
    if (!pad) return 0;
    uint32_t t = 0;
    const bool direct = controller_layout() != 0;
    auto add = [&](bool down, nx::PadControl c) {
        if (down) t |= 1u << unsigned(c);
    };
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST), direct ? nx::PadControl::B : nx::PadControl::A);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH), direct ? nx::PadControl::A : nx::PadControl::B);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH), direct ? nx::PadControl::Y : nx::PadControl::X);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST), direct ? nx::PadControl::X : nx::PadControl::Y);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), nx::PadControl::L);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), nx::PadControl::R);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START), nx::PadControl::Plus);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK), nx::PadControl::Minus);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK), nx::PadControl::StickL);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK), nx::PadControl::StickR);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT), nx::PadControl::Left);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP), nx::PadControl::Up);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT), nx::PadControl::Right);
    add(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN), nx::PadControl::Down);
    add(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 12000, nx::PadControl::ZL);
    add(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 12000, nx::PadControl::ZR);
    return t;
}

static void apply_gamepad_tokens(uint32_t tokens, PadState& p) {
    for (int i = 0; i < int(nx::kPadControlCount); i++) {
        if (!(tokens & (1u << unsigned(i)))) continue;
        nx::KeyBind b;
        if (!nx::gamepad_bind_for_control(nx::PadControl(i), &b)) continue;
        p.buttons |= b.bit;
        if (b.axis == 1) p.lx = b.value;
        else if (b.axis == 2) p.ly = b.value;
    }
}

static void merge_pad(PadState& dst, const PadState& src) {
    dst.buttons |= src.buttons;
    dst.buttons_edge |= src.buttons_edge;
    if (src.lx || src.ly) dst.lx = src.lx, dst.ly = src.ly;
    if (src.rx || src.ry) dst.rx = src.rx, dst.ry = src.ry;
}

static void sample_input() {
    // Controller slots (index 0 is the first SDL gamepad, index 1 the second).
    if (!pad1) {
        int n = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&n);
        if (ids && n > 0) pad1 = SDL_OpenGamepad(ids[0]);
        SDL_free(ids);
    }
    if (pad1 && !SDL_GamepadConnected(pad1)) {
        SDL_CloseGamepad(pad1);
        pad1 = nullptr;
    }
    if (!pad2) {
        int n = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&n);
        if (ids && n > 1) pad2 = SDL_OpenGamepad(ids[1]);
        SDL_free(ids);
    }
    if (pad2 && !SDL_GamepadConnected(pad2)) {
        SDL_CloseGamepad(pad2);
        pad2 = nullptr;
    }

    // The HUD prompts follow the first connected controller; none -> keyboard keycaps.
    {
        SDL_Gamepad* active = pad1 ? pad1 : pad2;
        int layout = 3;
        const char* name = active ? SDL_GetGamepadName(active) : nullptr;
        if (active) {
            int kind = controller_layout_from_name(name);
            layout = kind >= 0 ? kind : 1;
        }
        int prev = g_pad_layout.exchange(layout, std::memory_order_relaxed);
        if (prev != layout)
            log("input: controller layout %d (%s)%s%s", layout,
                layout == 3 ? "Keyboard" : layout == 2 ? "PlayStation" : layout == 1 ? "Xbox/PC" : "Nintendo/Switch",
                name ? ": " : "", name ? name : "");
    }

    const bool* kb_state = g_window ? SDL_GetKeyboardState(nullptr) : nullptr;

    PadState kb, gp[2];
    if (g_window && !nx::dbg::menu_visible()) {
        if (kb_state) {
            for (uint32_t sc = 0; sc < SDL_SCANCODE_COUNT; sc++) {
                if (!kb_state[sc]) continue;
                const nx::KeyEffect e = nx::keymap_effect_for(sc);
                kb.buttons |= e.buttons;
                if (!kbd_prev_p1[sc]) kb.buttons_edge |= e.buttons;
                if (e.lx) kb.lx = e.lx;
                if (e.ly) kb.ly = e.ly;
            }
            std::memcpy(kbd_prev_p1, kb_state, SDL_SCANCODE_COUNT);
        }
    } else if (kb_state) {
        std::memcpy(kbd_prev_p1, kb_state, SDL_SCANCODE_COUNT);
    }

    const uint32_t t1 = gamepad_tokens(pad1);
    const uint32_t t2 = gamepad_tokens(pad2);
    apply_gamepad_tokens(t1, gp[0]);
    apply_gamepad_tokens(t2, gp[1]);
    auto axes = [&](SDL_Gamepad* pad, PadState& p) {
        if (!pad) return;
        auto ax = [&](SDL_GamepadAxis a, bool invert) {
            int v = SDL_GetGamepadAxis(pad, a);
            if (v > -7849 && v < 7849) return 0;
            v = std::clamp(v, -kStickMax, kStickMax);
            return invert ? -v : v;
        };
        p.lx = ax(SDL_GAMEPAD_AXIS_LEFTX, false);
        p.ly = ax(SDL_GAMEPAD_AXIS_LEFTY, true);
        p.rx = ax(SDL_GAMEPAD_AXIS_RIGHTX, false);
        p.ry = ax(SDL_GAMEPAD_AXIS_RIGHTY, true);
    };
    axes(pad1, gp[0]);
    axes(pad2, gp[1]);

    // Routing: controller 1 owns gamepad_slot() (default J2); controller 2 and the keyboard take the other slot.
    const int gpad_slot = nx::gamepad_slot();  // 1 or 2
    const int gp1_slot = gpad_slot - 1;
    const int gp2_slot = 1 - gp1_slot;
    const int kb_slot = 1 - gp1_slot;
    PadState out[2];
    merge_pad(out[kb_slot], kb);
    merge_pad(out[gp1_slot], gp[0]);
    merge_pad(out[gp2_slot], gp[1]);
    if (nx::inline_text::active()) {
        out[0] = PadState{};
        out[1] = PadState{};
        if (kb_state) std::memcpy(kbd_prev_p1, kb_state, SDL_SCANCODE_COUNT);
    }
    {
        std::lock_guard lk(g_raw_lock);
        g_raw_pad[0] = out[0];
        g_raw_pad[1] = out[1];
        g_slot_present[0] = true;
        g_slot_present[1] = (kb_slot == 1) || (gp1_slot == 1 && pad1) || (gp2_slot == 1 && pad2);
    }
}

void read_pad(PadState& p) {
    {
        std::lock_guard lk(g_raw_lock);
        p = g_raw_pad[0];
    }
    input_script(p);
}

bool read_pad2(PadState& p) {
    bool present = false;
    {
        std::lock_guard lk(g_raw_lock);
        p = g_raw_pad[1];
        present = g_slot_present[1];
    }
    input_script(p, 1);  // NX_INPUT_SCRIPT_P2
    return present || p.buttons || p.lx || p.ly || p.rx || p.ry;
}

// ---- audio: SDL3 stream, s16 stereo 48 kHz, fed from the queue of submitted buffers ----------------------------

namespace {
struct Pending {
    const uint8_t* data;
    size_t size, pos;
    void* ctx;
};
AudioDone g_done = nullptr;
SDL_AudioStream* g_stream = nullptr;
std::mutex g_audio;
std::deque<Pending> g_pending;

void SDLCALL audio_cb(void*, SDL_AudioStream* s, int additional, int) {
    uint8_t buf[4096];
    while (additional > 0) {
        int n = std::min<int>(additional, sizeof buf);
        int filled = 0;
        std::vector<void*> finished;
        {
            std::lock_guard lk(g_audio);
            while (filled < n && !g_pending.empty()) {
                Pending& p = g_pending.front();
                size_t take = std::min(size_t(n - filled), p.size - p.pos);
                std::memcpy(buf + filled, p.data + p.pos, take);
                filled += int(take);
                p.pos += take;
                if (p.pos == p.size) {
                    finished.push_back(p.ctx);
                    g_pending.pop_front();
                }
            }
        }
        if (filled < n) std::memset(buf + filled, 0, size_t(n - filled));  // underrun: silence
        SDL_PutAudioStreamData(s, buf, n);
        for (void* ctx : finished) g_done(ctx);
        additional -= n;
    }
}
}  // namespace

bool audio_open(AudioDone done) {
    g_done = done;
    // Headless test runs (and NX_MUTE=1) are silent: no device, the callers pace themselves with a timer.
    if (headless() || std::getenv("NX_MUTE")) return false;
    SDL_AudioSpec spec{SDL_AUDIO_S16LE, 2, 48000};
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_cb, nullptr);
    if (!g_stream) {
        log("audio: %s", SDL_GetError());
        return false;
    }
    SDL_ResumeAudioStreamDevice(g_stream);
    return true;
}

bool audio_submit(const void* data, size_t bytes, void* ctx) {
    if (!g_stream) return false;
    std::lock_guard lk(g_audio);
    g_pending.push_back({static_cast<const uint8_t*>(data), bytes, 0, ctx});
    return true;
}

void audio_set_delay_ms(uint32_t) {}

uint32_t audio_queued() {
    std::lock_guard lk(g_audio);
    return uint32_t(g_pending.size());
}

void audio_pause(bool paused) {
    if (!g_stream) return;
    if (paused)
        SDL_PauseAudioStreamDevice(g_stream);
    else
        SDL_ResumeAudioStreamDevice(g_stream);
}

// ---- Vulkan (the system loader, through SDL) ------------------------------------------------------------------

void* vulkan_get_instance_proc_addr() {
    static void* gipa = [] {
        if (!SDL_Vulkan_LoadLibrary(nullptr)) {
            log_line(SDL_GetError());
            return static_cast<void*>(nullptr);
        }
        return reinterpret_cast<void*>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    }();
    return gipa;
}

// The window system's surface extension (VK_KHR_xlib_surface, VK_KHR_wayland_surface, ...): SDL lists it next to
// VK_KHR_surface, which vk_bridge.cpp adds by itself.
const char* vulkan_surface_extension() {
    static const char* ext = [] {
        const char* found = "VK_KHR_xlib_surface";
        Uint32 n = 0;
        const char* const* names = SDL_Vulkan_GetInstanceExtensions(&n);
        for (Uint32 k = 0; names && k < n; k++)
            if (std::strcmp(names[k], VK_KHR_SURFACE_EXTENSION_NAME) != 0) found = names[k];
        log("platform: %s video driver, %s", SDL_GetCurrentVideoDriver(), found);
        return found;
    }();
    return ext;
}

int vulkan_create_surface(void* instance, void* native_window, uint64_t* surface, void* /*gipa: SDL's own*/) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    bool ok = false;
    run_on_main([&] {
        ok = native_window && SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(native_window),
                                                       static_cast<VkInstance>(instance), nullptr, &s);
        if (!ok) log("platform: SDL_Vulkan_CreateSurface: %s", SDL_GetError());
    });
    *surface = reinterpret_cast<uint64_t>(s);
    return ok ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

// ---- native text prompt (nn::swkbd::ShowKeyboard HLE) ---------------------------------------------------------
// The game's P-card/name fields use the Switch software keyboard applet. Show the desktop's text entry dialog
// (zenity/kdialog/yad, terminal fallback) and return the typed text as UTF-8; false means the player cancelled.
namespace {
std::string shell_quote(const std::string& s) {
    std::string q = "'";
    for (char c : s) {
        if (c == '\'') q += "'\\''";
        else q += c;
    }
    q += "'";
    return q;
}

enum class PromptResult { Ok, Cancel, Missing };

PromptResult prompt_command(const std::string& cmd, std::string& out) {
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return PromptResult::Missing;
    out.clear();
    char buf[4096];
    while (std::fgets(buf, sizeof buf, f)) out += buf;
    int st = pclose(f);
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (code == 127) return PromptResult::Missing;  // helper binary not installed
    if (code != 0) return PromptResult::Cancel;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return PromptResult::Ok;
}
}  // namespace

bool text_input(const std::string& title, const std::string& hint, const std::string& initial, int max_len,
                bool password, std::string& out) {
    (void)max_len;
    if (const char* e = std::getenv("NX_SWKBD_TEXT")) {
        out = e;
        return true;
    }
    if (const char* e = std::getenv("NX_SWKBD_CANCEL"); e && *e == '1') return false;
    const std::string t = title.empty() ? "P4AU" : title;
    const std::string p = hint.empty() ? t : hint;
    std::vector<std::string> cmds;
    if (password) {
        cmds.push_back("zenity --password --title=" + shell_quote(t) + " --text=" + shell_quote(p) + " 2>/dev/null");
        cmds.push_back("kdialog --title " + shell_quote(t) + " --password " + shell_quote(p) + " 2>/dev/null");
        cmds.push_back("yad --entry --hide-text --title=" + shell_quote(t) + " --text=" + shell_quote(p) +
                       " --width=520 2>/dev/null");
    } else {
        cmds.push_back("zenity --entry --title=" + shell_quote(t) + " --text=" + shell_quote(p) +
                       " --entry-text=" + shell_quote(initial) + " --width=520 2>/dev/null");
        cmds.push_back("kdialog --title " + shell_quote(t) + " --inputbox " + shell_quote(p) + " " +
                       shell_quote(initial) + " 2>/dev/null");
        cmds.push_back("yad --entry --title=" + shell_quote(t) + " --text=" + shell_quote(p) +
                       " --entry-text=" + shell_quote(initial) + " --width=520 2>/dev/null");
    }
    for (const std::string& cmd : cmds) {
        std::string result;
        PromptResult r = prompt_command(cmd, result);
        if (r == PromptResult::Ok) {
            out = result;
            return true;
        }
        if (r == PromptResult::Cancel) return false;
    }
    if (!isatty(STDIN_FILENO)) return false;
    std::fprintf(stderr, "\n[%s]\n%s", t.c_str(), p.c_str());
    if (!initial.empty()) std::fprintf(stderr, " (%s)", initial.c_str());
    std::fprintf(stderr, "\n> ");
    std::fflush(stderr);
    char buf[4096];
    if (!std::fgets(buf, sizeof buf, stdin)) return false;
    std::string line(buf);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    out = line;
    return true;
}

bool text_overlay_platform_begin(const std::string&, const std::string&, const std::string&, int, bool) {
    run_on_main([] {
        if (g_window) SDL_StartTextInput(g_window);
    });
    return true;
}

void text_overlay_platform_end() {
    run_on_main([] {
        if (g_window) SDL_StopTextInput(g_window);
    });
}

}  // namespace nx::plat

// ---- crash handler and entry ----------------------------------------------------------------------------------

namespace {

void crash_handler(int sig, siginfo_t* info, void* uc) {
    if (sig == SIGSEGV || sig == SIGBUS) {
        bool handled = nx::rollback::fault_handler(info->si_addr);    // rollback dirty-page traps
        handled = nx::plat::write_watch_fault(info->si_addr) || handled;  // write_watch.cpp
        if (handled) return;
    }
    const auto& m = static_cast<ucontext_t*>(uc)->uc_mcontext;
    Dl_info d{};
    uint64_t pc = uint64_t(m.gregs[REG_RIP]);
    dladdr(reinterpret_cast<void*>(pc), &d);
    nx::log("CRASH: signal %d at %s+%llx (%s), data address %llx", sig, d.dli_fname ? d.dli_fname : "?",
            (unsigned long long)(pc - uint64_t(d.dli_fbase)), d.dli_sname ? d.dli_sname : "?",
            (unsigned long long)uint64_t(info->si_addr));
    char tname[32] = {};
    pthread_getname_np(pthread_self(), tname, sizeof tname);
    Dl_info self_d{};
    dladdr(reinterpret_cast<void*>(&crash_handler), &self_d);
    const uint64_t self_base = uint64_t(self_d.dli_fbase);
    nx::log("  thread '%s' host rip %llx rsp %llx rbp %llx (exe base %llx) frame %llu code %d",
            tname, (unsigned long long)pc, (unsigned long long)m.gregs[REG_RSP],
            (unsigned long long)m.gregs[REG_RBP], (unsigned long long)self_base,
            (unsigned long long)nx::g_frame.load(), info->si_code);
    nx::log("  rax %llx rdi %llx rsi %llx rdx %llx rcx %llx r11 %llx r8 %llx r9 %llx r10 %llx",
            (unsigned long long)m.gregs[REG_RAX], (unsigned long long)m.gregs[REG_RDI],
            (unsigned long long)m.gregs[REG_RSI], (unsigned long long)m.gregs[REG_RDX],
            (unsigned long long)m.gregs[REG_RCX], (unsigned long long)m.gregs[REG_R11],
            (unsigned long long)m.gregs[REG_R8], (unsigned long long)m.gregs[REG_R9],
            (unsigned long long)m.gregs[REG_R10]);
    nx::CPU& c = nx::current_cpu();
    nx::KThread* kt = nx::self_thread();
    nx::log("  guest lr %s  sp %llx  hle %s", nx::describe(c.x[30]).c_str(), (unsigned long long)c.x[31],
            kt && kt->hle.load() ? kt->hle.load() : "(guest code)");
    for (int k = 0; k < 32; k += 4)
        nx::log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)c.x[k], (unsigned long long)c.x[k + 1],
                (unsigned long long)c.x[k + 2], (unsigned long long)c.x[k + 3]);
    nx::backtrace(c);
    nx::log_recent_files();
    std::fflush(nullptr);
    signal(sig, SIG_DFL);
    raise(sig);
}

void game_thread() {
    try {
        nx::boot();
    } catch (const nx::LongJmp& j) {
        nx::fatal("longjmp to buffer %llx with no setjmp frame", (unsigned long long)j.buf);
    } catch (const std::exception& e) {
        nx::fatal("host exception: %s", e.what());
    }
}

}  // namespace

// Player settings like Android's config.txt: NX_* lines in <data root>/config.txt become environment variables
// for the settings the environment did not already set (the launcher's variables win; the same file works when
// p4au is started directly). Graphics presets, scene scale, FPS counter, fullscreen, etc.
static void load_pc_config() {
    const std::string path = nx::plat::data_root() + "/config.txt";
    FILE* f = nx::plat::fopen_utf8(path, "rb");
    if (!f) return;
    char line[1024];
    int applied = 0;
    while (std::fgets(line, sizeof line, f)) {
        size_t n = std::strlen(line);
        while (n && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ' || line[n - 1] == '\t'))
            line[--n] = 0;
        if (std::strncmp(line, "NX_", 3) != 0) continue;
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char* key = line;
        const char* value = eq + 1;
        if (std::getenv(key)) continue;
        if (setenv(key, value, 0) == 0) applied++;
    }
    std::fclose(f);
    if (applied) nx::log("config: %d NX_* settings from %s", applied, path.c_str());
}

// State shared with the Linux launcher's Discord Rich Presence: the game writes whether an online RED battle is
// active; the launcher combines it with the account's room/ranked session on the private server.
static void update_presence_state() {
    static uint64_t last_ms = 0;
    static uint64_t last_write_ms = 0;
    static int last_online = -1;
    static char last_codes[2][4] = {};
    static char last_mode[24] = {};
    const uint64_t now = SDL_GetTicks();
    if (last_ms && now - last_ms < 400) return;
    last_ms = now;
    const int online = nx::red::in_battle() ? 1 : 0;
    char codes[2][4] = {};
    if (online) nx::presence::character_codes(codes);
    char mode[24] = {};
    nx::presence::screen_mode(mode);
    const bool same = online == last_online && std::memcmp(codes, last_codes, sizeof codes) == 0 &&
                      std::memcmp(mode, last_mode, sizeof mode) == 0;
    if (same && now - last_write_ms < 1000) return;
    last_online = online;
    last_write_ms = now;
    std::memcpy(last_codes, codes, sizeof codes);
    std::memcpy(last_mode, mode, sizeof mode);
    const std::string path = nx::plat::data_root() + "/presence_state.txt";
    FILE* f = nx::plat::fopen_utf8(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "online_battle=%d\noffline_battle=0\np1_code=%s\np2_code=%s\nmode=%s\n", online, codes[0],
                 codes[1], mode);
    std::fclose(f);
}

int main() {
    load_pc_config();
    nx::plat::g_main_thread = pthread_self();

    // The crash handler runs on its own stack: a guest stack overflow would leave it none.
    static std::vector<uint8_t> alt(1 << 20);
    stack_t ss{};
    ss.ss_sp = alt.data();
    ss.ss_size = alt.size();
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    nx::plat::start_memory_guard();  // before anything can grow: a leak must never freeze the machine

    // PC control maps (edited in-game in Options -> Ajustes de botones): keymap.txt, gamepad.txt and controls.txt.
    nx::controls_load(nx::plat::data_root());
    nx::log("controls: keyboard J%d (%zu bindings), gamepad J%d (keymap.txt/gamepad.txt/controls.txt)",
            nx::keyboard_slot(), nx::keymap_entries().size(), nx::gamepad_slot());

    // The game on its own thread, with a big stack (recompiled calls nest deeply); the main thread keeps the event
    // loop.
    nx::plat::start_thread([](void*) { game_thread(); nx::plat::exit_process(0); }, nullptr, 64ull << 20);

    using namespace nx::plat;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (nx::dbg::menu_event(e)) continue;  // the F1 menu's own window
            if (nx::inline_text::active()) {
                if (e.type == SDL_EVENT_TEXT_INPUT) {
                    nx::inline_text::feed(e.text.text);
                    continue;
                }
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    if (e.key.scancode == SDL_SCANCODE_BACKSPACE) nx::inline_text::backspace();
                    else if (e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER)
                        nx::inline_text::submit();
                    else if (e.key.scancode == SDL_SCANCODE_ESCAPE) nx::inline_text::cancel();
                    continue;
                }
            }
            switch (e.type) {
            case SDL_EVENT_QUIT:
                nx::log("platform: quit requested (window closed)");
                exit_process(0);
            case SDL_EVENT_WINDOW_MINIMIZED:
            case SDL_EVENT_WINDOW_HIDDEN:
                if (g_window && e.window.windowID == SDL_GetWindowID(g_window)) {
                    g_minimized = true;
                    audio_pause(true);
                }
                break;
            case SDL_EVENT_WINDOW_RESTORED:
            case SDL_EVENT_WINDOW_SHOWN:
                if (g_window && e.window.windowID == SDL_GetWindowID(g_window)) {
                    g_minimized = false;
                    audio_pause(false);
                }
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                g_pixel_w = uint32_t(e.window.data1), g_pixel_h = uint32_t(e.window.data2);
                break;
            case SDL_EVENT_KEY_DOWN:
                if (e.key.scancode == SDL_SCANCODE_F1 && !e.key.repeat && g_window &&
                    e.key.windowID == SDL_GetWindowID(g_window)) {
                    nx::dbg::menu_toggle();
                } else if ((e.key.scancode == SDL_SCANCODE_F11 ||
                            (e.key.scancode == SDL_SCANCODE_RETURN && (e.key.mod & SDL_KMOD_ALT))) &&
                           g_window && e.key.windowID == SDL_GetWindowID(g_window)) {
                    SDL_SetWindowFullscreen(g_window, !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN));
                }
                break;
            default:
                break;
            }
        }
        std::deque<std::function<void()>> work;
        {
            std::lock_guard lk(g_main_lock);
            work.swap(g_main_work);
        }
        for (auto& fn : work) fn();
        sample_input();
        nx::dbg::menu_poll();
        update_presence_state();
        SDL_Delay(2);
    }
}
