// Windows host: memory, threads, time, files, the game window (F11 / Alt+Enter fullscreen), XInput + keyboard,
// XAudio2, the Vulkan loader and win32 surface, crash handler, hardware watchpoints (NX_WATCH) and main().
#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

#include <windows.h>
#include <xaudio2.h>
#include <xinput.h>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include <nx/game.h>
#include <nx/runtime.h>

#include "controller_icons.h"
#include "kernel.h"
#include "keymap.h"
#include "platform.h"
#include "win_menu.h"

namespace nx {
HWND g_window = nullptr;
void boot();
}  // namespace nx

namespace nx::plat {

// ---- memory ---------------------------------------------------------------------------------------------------

bool reserve(uint64_t addr, uint64_t size) {
    return VirtualAlloc(reinterpret_cast<void*>(addr), size, MEM_RESERVE, PAGE_NOACCESS) != nullptr;
}

bool commit(uint64_t addr, uint64_t size) {
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
    return VirtualAlloc(reinterpret_cast<void*>(a), e - a, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

void decommit(uint64_t addr, uint64_t size) { VirtualFree(reinterpret_cast<void*>(addr), size, MEM_DECOMMIT); }

// ---- threads and time -----------------------------------------------------------------------------------------

struct ThreadStart {
    ThreadFn fn;
    void* arg;
};

void arm_rw_watches();  // NX_WATCH_RW, with the crash handler below

static DWORD WINAPI thread_entry(void* p) {
    ThreadStart s = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    arm_rw_watches();
    s.fn(s.arg);
    return 0;
}

void start_thread(ThreadFn fn, void* arg, size_t stack_size) {
    CreateThread(nullptr, stack_size, thread_entry, new ThreadStart{fn, arg}, STACK_SIZE_PARAM_IS_A_RESERVATION,
                 nullptr);
}

uint64_t thread_stack_top() { return 0; }
void exit_thread() { ExitThread(0); }
void exit_process(int code) { ExitProcess(UINT(code)); }
void sleep_ns(int64_t ns) {
    if (ns <= 0) { SwitchToThread(); return; }
    // std::this_thread::sleep_for uses the default Windows timer (~15.6 ms unless something raised the resolution).
    // The movie pump (2 ms), guest sleeps and frame pacing need millisecond waits: a high-resolution waitable timer
    // wakes in ~1 ms without changing the global timer resolution. Older Windows: fall back to sleep_for.
    static thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* HIGH_RESOLUTION */,
                                                              TIMER_ALL_ACCESS);
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(1, ns / 100);  // relative time, 100 ns units
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
}

void wait_until_ns(uint64_t deadline_ns) {
    for (;;) {
        const uint64_t now = monotonic_ns();
        if (now >= deadline_ns) break;
        sleep_ns(int64_t(deadline_ns - now));
    }
}
void yield() { SwitchToThread(); }
void set_thread_name(const char*) {}
float default_render_scale() { return 1.0f; }
void release_window(void*) {}
uint64_t window_generation() { return 1; }
void audio_pause(bool) {}

std::string setting(const std::string& key) {
    std::string env = "NX_";
    for (char ch : key) env += char(std::toupper(static_cast<unsigned char>(ch)));
    const char* v = std::getenv(env.c_str());
    return v ? v : "";
}

// The user's locale ("es-MX").
std::string system_language() {
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    if (!GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH)) return "";
    std::string s;
    for (wchar_t* w = name; *w; w++) s += char(*w < 128 ? *w : '?');
    return s;
}
int64_t current_thread_id() { return int64_t(GetCurrentThreadId()); }
bool profile(const int64_t*, const uint64_t* const*, size_t, int, const std::string&) { return false; }

uint64_t monotonic_ns() {
    static const LARGE_INTEGER f = [] {
        LARGE_INTEGER x;
        QueryPerformanceFrequency(&x);
        return x;
    }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return uint64_t(double(t.QuadPart) * 1e9 / double(f.QuadPart));
}

// ---- files and output -----------------------------------------------------------------------------------------

FILE* fopen_utf8(const std::string& path, const char* mode) {
    std::wstring wp = std::filesystem::u8path(path).wstring();
    std::wstring wm(mode, mode + std::strlen(mode));
    return _wfopen(wp.c_str(), wm.c_str());
}
int64_t ftell64(FILE* f) { return _ftelli64(f); }
int fseek64(FILE* f, int64_t off, int origin) { return _fseeki64(f, off, origin); }
uint64_t read_at(FILE* f, int64_t off, void* buf, uint64_t size) {
    _lock_file(f);  // seek + read as one step for this FILE
    _fseeki64_nolock(f, off, SEEK_SET);
    uint64_t n = _fread_nolock(buf, 1, size, f);
    _unlock_file(f);
    return n;
}
bool make_dirs(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(path), ec);
    return !ec;
}

void log_line(const char* line) { std::fprintf(stderr, "%s\n", line); }

std::string data_root() {
    const char* r = std::getenv("NX_DATA_ROOT");
    return r ? r : nx::game::kInfo.pc_data_root;
}

// ---- window ---------------------------------------------------------------------------------------------------

static std::wstring widen(const char* s) { return std::wstring(s, s + std::strlen(s)); }  // ASCII titles
// The game renders its swapchain at the render resolution; the window can be any size (the compositor scales).

static constexpr DWORD kWindowed = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
static bool g_fullscreen = false;
static WINDOWPLACEMENT g_placement{sizeof(WINDOWPLACEMENT)};

static void switch_fullscreen(HWND h) {
    if (!g_fullscreen) {
        MONITORINFO mi{sizeof mi};
        GetWindowPlacement(h, &g_placement);
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongW(h, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongW(h, GWL_STYLE, kWindowed);
        SetWindowPlacement(h, &g_placement);
        SetWindowPos(h, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    g_fullscreen = !g_fullscreen;
}

void toggle_fullscreen() {
    if (g_window) switch_fullscreen(g_window);
}

bool window_fullscreen() { return g_fullscreen; }

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_CLOSE:
            log("window closed");
            ExitProcess(0);
        case WM_KEYDOWN:
            if (w == VK_F11) switch_fullscreen(h);
            else if (w == VK_F1) {
                if (!(l & 0x40000000)) nx::winmenu::toggle(h);  // ignore key repeat
                return 0;
            }
            break;
        case WM_SYSKEYDOWN:
            if (w == VK_RETURN) {  // Alt+Enter
                switch_fullscreen(h);
                return 0;
            }
            break;
        case WM_SYSCHAR:
            if (w == VK_RETURN) return 0;  // no beep
            break;
    }
    return DefWindowProcW(h, msg, w, l);
}

// The window lives on its own thread so its message loop keeps running whatever the game threads do.
static void window_thread(std::atomic<bool>* ready) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    const std::wstring cls = widen(nx::game::kInfo.title) + L"Recomp";  // tools/capture.ps1 finds the window by it
    wc.lpszClassName = cls.c_str();
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    // The render resolution's aspect (NX_RESOLUTION, default 16:9), about 80% of the screen height, centred.
    unsigned rw = 16, rh = 9;
    if (const char* r = std::getenv("NX_RESOLUTION")) std::sscanf(r, "%ux%u", &rw, &rh);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int ch = std::max(540, sh * 8 / 10), cw = int(int64_t(ch) * rw / std::max(1u, rh));
    RECT r{0, 0, cw, ch};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2, y = (sh - h) / 2;
    // NX_HEADLESS: created hidden (the surface still needs a window), never brought to the front.
    const DWORD style = headless() ? (kWindowed & ~WS_VISIBLE) : kWindowed;
    g_window = CreateWindowW(wc.lpszClassName, (widen(nx::game::kInfo.title) + L" (Switch recomp)  -  F1: diagnostico, F11: fullscreen").c_str(), style,
                             std::max(0, x), std::max(0, y), w, h, nullptr, nullptr, wc.hInstance, nullptr);
    nx::winmenu::init();
    if (const char* f = std::getenv("NX_FULLSCREEN"); f && *f == '1' && !headless()) switch_fullscreen(g_window);
    if (!headless()) SetForegroundWindow(g_window);
    *ready = true;
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

void* create_window() {
    if (!g_window) {
        static std::atomic<bool> ready{false};
        std::thread(window_thread, &ready).detach();
        while (!ready) Sleep(1);
    }
    return g_window;
}

bool window_minimized() { return g_window && IsIconic(g_window); }

void window_size(uint32_t& w, uint32_t& h) {
    RECT r{};
    if (g_window) GetClientRect(g_window, &r);
    w = uint32_t(r.right - r.left);
    h = uint32_t(r.bottom - r.top);
}

void screen_size(uint32_t& w, uint32_t& h) { window_size(w, h); }

// ---- input: XInput pad 0 + keyboard (player 1), XInput pad 1 (player 2) ---------------------------------------

static std::atomic<uint32_t> g_xinput_connected{0};

int controller_layout() {
    const int o = controller_layout_override();
    if (o >= 0) return o;
    return g_xinput_connected.load(std::memory_order_relaxed) ? 1 : 0;  // XInput = Xbox/PC pads; none -> Switch HUD
}

bool headless() {  // NX_HEADLESS (platform.h)
    static const bool on = std::getenv("NX_HEADLESS") != nullptr;
    return on;
}

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

static XInputGetStateFn load_xinput() {
    static XInputGetStateFn fn = [] {
        for (const wchar_t* dll : {L"XInput1_4.dll", L"XInput1_3.dll", L"XInput9_1_0.dll"}) {
            HMODULE m = LoadLibraryW(dll);
            if (!m) continue;
            auto f = reinterpret_cast<XInputGetStateFn>(GetProcAddress(m, "XInputGetState"));
            if (f) return f;
        }
        return static_cast<XInputGetStateFn>(nullptr);
    }();
    return fn;
}

// Shared PC control maps on Windows: keyboard (SDL scancodes via keymap.txt), controller (gamepad.txt), and the
// controller player slot (controls.txt). Input is sampled once into both slots and read_pad/read_pad2 copy them, so
// the Windows path uses the same routing/capture rules as Linux while keeping the XInput polling cadence.
namespace win_input {

constexpr uint32_t kScCount = 256;
std::mutex g_m;
PadState g_slots[2];
bool g_present[2] = {true, false};

uint32_t gamepad_tokens(const XINPUT_GAMEPAD& g) {
    uint32_t t = 0;
    const bool nintendo = controller_layout() == 0;
    auto add = [&](bool down, nx::PadControl c) {
        if (down) t |= 1u << unsigned(c);
    };
    if (nintendo) {
        add((g.wButtons & XINPUT_GAMEPAD_B) != 0, nx::PadControl::A);
        add((g.wButtons & XINPUT_GAMEPAD_A) != 0, nx::PadControl::B);
        add((g.wButtons & XINPUT_GAMEPAD_Y) != 0, nx::PadControl::X);
        add((g.wButtons & XINPUT_GAMEPAD_X) != 0, nx::PadControl::Y);
    } else {
        add((g.wButtons & XINPUT_GAMEPAD_A) != 0, nx::PadControl::A);
        add((g.wButtons & XINPUT_GAMEPAD_B) != 0, nx::PadControl::B);
        add((g.wButtons & XINPUT_GAMEPAD_X) != 0, nx::PadControl::X);
        add((g.wButtons & XINPUT_GAMEPAD_Y) != 0, nx::PadControl::Y);
    }
    add((g.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0, nx::PadControl::L);
    add((g.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0, nx::PadControl::R);
    add(g.bLeftTrigger > 100, nx::PadControl::ZL);
    add(g.bRightTrigger > 100, nx::PadControl::ZR);
    add((g.wButtons & XINPUT_GAMEPAD_START) != 0, nx::PadControl::Plus);
    add((g.wButtons & XINPUT_GAMEPAD_BACK) != 0, nx::PadControl::Minus);
    add((g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0, nx::PadControl::Left);
    add((g.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0, nx::PadControl::Up);
    add((g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0, nx::PadControl::Right);
    add((g.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0, nx::PadControl::Down);
    add((g.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0, nx::PadControl::StickL);
    add((g.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0, nx::PadControl::StickR);
    return t;
}

void apply_tokens(uint32_t tokens, PadState& p) {
    for (int i = 0; i < int(nx::kPadControlCount); i++) {
        if (!(tokens & (1u << unsigned(i)))) continue;
        nx::KeyBind b;
        if (!nx::gamepad_bind_for_control(nx::PadControl(i), &b)) continue;
        p.buttons |= b.bit;
        if (b.axis == 1) p.lx = b.value;
        else if (b.axis == 2) p.ly = b.value;
    }
}

void merge_pad(PadState& dst, const PadState& src) {
    dst.buttons |= src.buttons;
    dst.buttons_edge |= src.buttons_edge;
    if (src.lx || src.ly) dst.lx = src.lx, dst.ly = src.ly;
    if (src.rx || src.ry) dst.rx = src.rx, dst.ry = src.ry;
}

void sample_locked() {
    static uint64_t next_probe[2] = {0, 0};
    static bool connected[2] = {false, false};
    static XINPUT_GAMEPAD cached[2] = {};
    const uint64_t now = monotonic_ns();
    XInputGetStateFn get_state = load_xinput();
    for (int i = 0; i < 2; i++) {
        if (!get_state) {
            connected[i] = false;
            continue;
        }
        if (!connected[i] && now < next_probe[i]) continue;
        XINPUT_STATE xs{};
        if (get_state(DWORD(i), &xs) == ERROR_SUCCESS) {
            if (!connected[i]) {
                connected[i] = true;
                if (i == 0) g_xinput_connected.fetch_or(1u, std::memory_order_relaxed);
                else g_xinput_connected.fetch_or(2u, std::memory_order_relaxed);
            }
            cached[i] = xs.Gamepad;
        } else {
            if (connected[i] && i == 0) g_xinput_connected.fetch_and(~1u, std::memory_order_relaxed);
            if (connected[i] && i == 1) g_xinput_connected.fetch_and(~2u, std::memory_order_relaxed);
            connected[i] = false;
            cached[i] = XINPUT_GAMEPAD{};
            next_probe[i] = now + (i == 0 ? 250'000'000ull : 2'000'000'000ull);
        }
    }

    const bool focused = g_window && GetForegroundWindow() == g_window;
    uint8_t key_down[kScCount] = {};
    for (uint32_t sc = 1; sc < kScCount; sc++) {
        const int vk = nx::key_scancode_windows_vk(sc);
        if (!vk) continue;
        key_down[sc] = (focused && (GetAsyncKeyState(vk) & 0x8000) != 0) ? 1 : 0;
    }
    const uint32_t tokens[2] = {gamepad_tokens(cached[0]), gamepad_tokens(cached[1])};

    PadState kb, gp[2];
    for (uint32_t sc = 1; sc < kScCount; sc++) {
        if (!key_down[sc]) continue;
        nx::KeyBind b = nx::keymap_bind_for(sc);
        kb.buttons |= b.bit;
        if (b.axis == 1) kb.lx = b.value;
        else if (b.axis == 2) kb.ly = b.value;
    }
    apply_tokens(tokens[0], gp[0]);
    apply_tokens(tokens[1], gp[1]);
    auto axes = [&](const XINPUT_GAMEPAD& g, PadState& p) {
        auto dz = [](int v) { return (v > -7849 && v < 7849) ? 0 : std::max(-kStickMax, std::min(kStickMax, v)); };
        p.lx = dz(g.sThumbLX);
        p.ly = dz(g.sThumbLY);
        p.rx = dz(g.sThumbRX);
        p.ry = dz(g.sThumbRY);
    };
    axes(cached[0], gp[0]);
    axes(cached[1], gp[1]);

    const int gpad_slot = nx::gamepad_slot();  // 1 or 2
    const int gp1_slot = gpad_slot - 1;
    const int gp2_slot = 1 - gp1_slot;
    const int kb_slot = 1 - gp1_slot;
    PadState out[2];
    merge_pad(out[kb_slot], kb);
    merge_pad(out[gp1_slot], gp[0]);
    merge_pad(out[gp2_slot], gp[1]);
    g_slots[0] = out[0];
    g_slots[1] = out[1];
    g_present[0] = true;
    g_present[1] = (kb_slot == 1) || (gp1_slot == 1 && connected[0]) || (gp2_slot == 1 && connected[1]);
}

}  // namespace win_input

void read_pad(PadState& p) {
    {
        std::lock_guard lk(win_input::g_m);
        win_input::sample_locked();
        p = win_input::g_slots[0];
    }
    input_script(p);  // NX_INPUT_SCRIPT (input_script.cpp): unattended runs
}

bool read_pad2(PadState& p) {
    bool present = false;
    {
        std::lock_guard lk(win_input::g_m);
        win_input::sample_locked();
        p = win_input::g_slots[1];
        present = win_input::g_present[1];
    }
    input_script(p, 1);  // NX_INPUT_SCRIPT_P2
    return present || p.buttons != 0 || p.lx != 0 || p.ly != 0 || p.rx != 0 || p.ry != 0;
}

// ---- audio: XAudio2 -------------------------------------------------------------------------------------------

namespace {

std::atomic<uint32_t> g_queued{0};
AudioDone g_done = nullptr;

struct Voice : IXAudio2VoiceCallback {
    void STDMETHODCALLTYPE OnBufferEnd(void* ctx) noexcept override {
        auto* p = static_cast<std::pair<void*, std::vector<uint8_t>>*>(ctx);
        g_queued--;
        g_done(p->first);
        delete p;
    }
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) noexcept override {}
};

IXAudio2* g_xa = nullptr;
IXAudio2SourceVoice* g_voice = nullptr;
Voice g_callback;

using XAudio2CreateFn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);

XAudio2CreateFn load_xaudio2() {
    static XAudio2CreateFn fn = [] {
        for (const wchar_t* dll : {L"XAudio2_8.dll", L"XAudio2_7.dll"}) {
            HMODULE m = LoadLibraryW(dll);
            if (!m) continue;
            auto f = reinterpret_cast<XAudio2CreateFn>(GetProcAddress(m, "XAudio2Create"));
            if (f) return f;
        }
        return static_cast<XAudio2CreateFn>(nullptr);
    }();
    return fn;
}

}  // namespace

bool audio_open(AudioDone done) {
    g_done = done;
    // Headless test runs (and NX_MUTE=1) are silent: no device, the callers pace themselves with a timer.
    if (headless() || std::getenv("NX_MUTE")) return false;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    XAudio2CreateFn create = load_xaudio2();
    if (!create || FAILED(create(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR))) return false;
    IXAudio2MasteringVoice* master = nullptr;
    if (FAILED(g_xa->CreateMasteringVoice(&master))) return false;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = 48000 * 4;
    if (FAILED(g_xa->CreateSourceVoice(&g_voice, &wf, 0, 2.0f, &g_callback))) return false;
    g_voice->Start();
    return true;
}

bool audio_submit(const void* data, size_t bytes, void* ctx) {
    if (!g_voice) return false;
    auto* p = new std::pair<void*, std::vector<uint8_t>>(
        ctx, std::vector<uint8_t>(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes));
    XAUDIO2_BUFFER xb{};
    xb.AudioBytes = UINT32(bytes);
    xb.pAudioData = p->second.data();
    xb.pContext = p;
    g_queued++;
    g_voice->SubmitSourceBuffer(&xb);
    return true;
}

void audio_set_delay_ms(uint32_t) {}

uint32_t audio_queued() { return g_queued; }

// ---- Vulkan ---------------------------------------------------------------------------------------------------

void* vulkan_get_instance_proc_addr() {
    HMODULE m = LoadLibraryW(L"vulkan-1.dll");
    return m ? reinterpret_cast<void*>(GetProcAddress(m, "vkGetInstanceProcAddr")) : nullptr;
}

const char* vulkan_surface_extension() { return VK_KHR_WIN32_SURFACE_EXTENSION_NAME; }

int vulkan_create_surface(void* instance, void* native_window, uint64_t* surface, void* gipa) {
    auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipa)(static_cast<VkInstance>(instance), "vkCreateWin32SurfaceKHR"));
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance = GetModuleHandleW(nullptr);
    ci.hwnd = static_cast<HWND>(native_window);
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create(static_cast<VkInstance>(instance), &ci, nullptr, &s);
    *surface = reinterpret_cast<uint64_t>(s);
    return r;
}

bool text_input(const std::string&, const std::string&, const std::string&, int, bool, std::string& out) {
    if (const char* e = std::getenv("NX_SWKBD_TEXT")) {
        out = e;
        return true;
    }
    return false;
}

}  // namespace nx::plat

// ---- crash handler, watchpoints, entry --------------------------------------------------------------------------

namespace {

// NX_WATCH=<hex address>: hardware write watchpoint (DR0, 8 bytes) on the main thread; each write (up to 30) logs
// the host module/offset and the guest context.
uint64_t g_watch = 0;

void arm_watch(HANDLE thread) {
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    GetThreadContext(thread, &ctx);
    ctx.Dr0 = g_watch;
    ctx.Dr7 = (1ull << 0) | (1ull << 16) | (3ull << 18);  // L0, R/W0 = write, LEN0 = 8 bytes
    SetThreadContext(thread, &ctx);
}

void dump_guest(nx::CPU& c) {
    using namespace nx;
    log("  guest lr %s  sp %llx  tpidr %llx  tpidrro %llx", describe(c.x[30]).c_str(), (unsigned long long)c.x[31],
        (unsigned long long)c.tpidr, (unsigned long long)c.tpidrro);
    for (int k = 0; k < 32; k += 4)
        log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)c.x[k], (unsigned long long)c.x[k + 1],
            (unsigned long long)c.x[k + 2], (unsigned long long)c.x[k + 3]);
    backtrace(c);
}

uint64_t exe_va(void* p) { return uint64_t(p) - uint64_t(GetModuleHandleW(nullptr)) + 0x140000000ull; }

// NX_WATCH_RW=<hex address>[,<hex address>...]: up to four hardware read/write watchpoints (DR0-3, 4 bytes each) on
// every thread. Accesses are counted by (watchpoint, guest lr, host pc) and the counts logged every 3 s: for a leaf
// accessor the guest lr is its caller, so this tells who reads a field.
uint64_t g_rw_watch[4];
int g_rw_count = 0;
std::mutex g_rw_m;
std::map<std::tuple<int, uint64_t, uint64_t, uint64_t, uint64_t>, uint64_t> g_rw_hits;
uint64_t g_rw_last = 0;

LONG WINAPI rw_watch_handler(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !g_rw_count) return EXCEPTION_CONTINUE_SEARCH;
    DWORD64 dr6 = e->ContextRecord->Dr6;
    int which = -1;
    for (int k = 0; k < g_rw_count; k++)
        if (dr6 & (1ull << k)) which = k;
    if (which < 0) return EXCEPTION_CONTINUE_SEARCH;
    e->ContextRecord->Dr6 = 0;
    static thread_local bool inside = false;  // the logging below reads the watched words itself
    if (inside) return EXCEPTION_CONTINUE_EXECUTION;
    struct Guard {
        Guard() { inside = true; }
        ~Guard() { inside = false; }
    } guard;
    nx::CPU* c = nx::current_cpu_or_null();
    uint64_t lr = c ? c->x[30] : 0, pc = exe_va(e->ExceptionRecord->ExceptionAddress);
    uint64_t fp = c ? c->x[29] : 0, caller = 0;  // the frame's saved lr: the caller of a non-leaf accessor
    if (fp && nx::module_at(lr)) caller = nx::ld<uint64_t>(fp + 8);
    std::lock_guard lk(g_rw_m);
    g_rw_hits[{which, lr, pc, caller, c ? c->x[19] : 0}]++;
    uint64_t now = nx::plat::monotonic_ns();
    if (now - g_rw_last >= 3'000'000'000ull) {
        g_rw_last = now;
        nx::log("WATCH RW: %zu kinds of access in the last 3 s", g_rw_hits.size());
        for (const auto& [k, n] : g_rw_hits)
            nx::log("  %llx (now %08x) x%llu  guest lr %s  frame lr %s  x19 %llx  host %s.exe+%llx",
                    (unsigned long long)g_rw_watch[std::get<0>(k)], nx::ld<uint32_t>(g_rw_watch[std::get<0>(k)]),
                    (unsigned long long)n, nx::describe(std::get<1>(k)).c_str(), nx::describe(std::get<3>(k)).c_str(),
                    (unsigned long long)std::get<4>(k), nx::game::kInfo.id, (unsigned long long)std::get<2>(k));
        g_rw_hits.clear();
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

LONG WINAPI watch_handler(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !g_watch) return EXCEPTION_CONTINUE_SEARCH;
    nx::log("WATCH: %llx written (now %llx) at %s.exe+%llx (tools/symbolize.py)", (unsigned long long)g_watch,
            (unsigned long long)nx::ld<uint64_t>(g_watch), nx::game::kInfo.id, (unsigned long long)exe_va(e->ExceptionRecord->ExceptionAddress));
    if (nx::CPU* c = nx::current_cpu_or_null()) dump_guest(*c);
    else nx::log("  (host thread, no guest context: the loader)");
    static int hits = 0;
    if (++hits >= 30) e->ContextRecord->Dr7 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

// "<module>+<offset>" for a host code address; our own exe as the linker's VA (tools/symbolize.py reads the map).
std::string host_where(uint64_t pc) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(pc), &m))
        return "?";
    char b[MAX_PATH + 32];
    if (m == GetModuleHandleW(nullptr)) {
        std::snprintf(b, sizeof b, "%s.exe+%llx", nx::game::kInfo.id, (unsigned long long)exe_va(reinterpret_cast<void*>(pc)));
        return b;
    }
    char path[MAX_PATH] = "?";
    GetModuleFileNameA(m, path, MAX_PATH);
    const char* name = std::max(std::strrchr(path, '\\'), std::strrchr(path, '/'));
    std::snprintf(b, sizeof b, "%s+%llx", name ? name + 1 : path, (unsigned long long)(pc - uint64_t(m)));
    return b;
}

// The host call stack at the fault, unwound from its context with the x64 unwind tables.
void host_backtrace(const CONTEXT& at) {
    CONTEXT c = at;
    for (int k = 0; k < 16 && c.Rip; k++) {
        nx::log("  host #%-2d %s", k, host_where(c.Rip).c_str());
        DWORD64 base = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
        if (!f) {  // a leaf function: the return address is at rsp
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
            c.Rsp += 8;
            continue;
        }
        void* handler_data = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &handler_data, &frame, nullptr);
    }
}

LONG WINAPI crash_handler(EXCEPTION_POINTERS* e) {
    auto* r = e->ExceptionRecord;
    uint64_t info = r->NumberParameters > 1 ? r->ExceptionInformation[1] : 0;
    nx::log("CRASH: exception %08lx at %s (tools/symbolize.py for the exe), data address %llx", r->ExceptionCode,
            host_where(uint64_t(r->ExceptionAddress)).c_str(), (unsigned long long)info);
    host_backtrace(*e->ContextRecord);
    dump_guest(nx::current_cpu());
    nx::log_recent_files();
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

void nx::plat::arm_rw_watches() {
    if (!g_rw_count) return;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    HANDLE self = GetCurrentThread();
    GetThreadContext(self, &ctx);
    DWORD64* dr[4] = {&ctx.Dr0, &ctx.Dr1, &ctx.Dr2, &ctx.Dr3};
    ctx.Dr7 = 0;
    for (int k = 0; k < g_rw_count; k++) {
        *dr[k] = g_rw_watch[k];
        ctx.Dr7 |= (1ull << (2 * k)) | (3ull << (16 + 4 * k)) | (3ull << (18 + 4 * k));  // Lk, R/W = read/write, LEN = 4
    }
    SetThreadContext(self, &ctx);
}

// NX_THROW_TRACE=1: log the host call stack of every C++ throw that is not a guest longjmp (first chance).
LONG WINAPI throw_tracer(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != 0xE06D7363) return EXCEPTION_CONTINUE_SEARCH;
    void* frames[24];
    USHORT n = RtlCaptureStackBackTrace(0, 24, frames, nullptr);
    std::string s = "C++ throw, host stack:";
    for (USHORT k = 0; k < n; k++) {
        char b[32];
        std::snprintf(b, sizeof b, " %llx", (unsigned long long)exe_va(frames[k]));
        s += b;
    }
    nx::log("%s", s.c_str());
    return EXCEPTION_CONTINUE_SEARCH;
}

// Windows ASLR (especially with mandatory ASLR) sometimes maps a DLL or the exe itself inside one of the fixed
// guest ranges (0x58_0000_0000..0x6c_0000_0000): the reservation then fails before anything was initialised.
// Relaunching the process gets a fresh random layout; up to 6 times, the parent waits and mirrors the child's exit
// code so the launcher still sees one game process.
[[noreturn]] static void relaunch_after_collision(const nx::plat::AddressCollision& c) {
    char buf[16] = {};
    const DWORD n = GetEnvironmentVariableA("NX_ASLR_RETRY", buf, sizeof buf);
    const int attempt = n ? std::atoi(buf) : 0;
    if (attempt >= 6) nx::fatal("cannot reserve %s at %llx (+%llx): the range is in use after %d relaunches", c.what,
                                (unsigned long long)c.addr, (unsigned long long)c.size, attempt);
    nx::log("memory: %s range at %llx is occupied by a Windows ASLR image; relaunching the game (attempt %d)",
            c.what, (unsigned long long)c.addr, attempt + 1);
    SetEnvironmentVariableA("NX_ASLR_RETRY", std::to_string(attempt + 1).c_str());
    for (DWORD h : {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE}) {
        HANDLE x = GetStdHandle(h);
        if (x && x != INVALID_HANDLE_VALUE) SetHandleInformation(x, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    }
    std::wstring cmd = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi))
        nx::fatal("cannot relaunch after address collision: CreateProcess error %lu", GetLastError());
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    ExitProcess(code);
}

// Player settings for PC, like Android's config.txt: NX_* lines in <data root>/config.txt become environment
// variables for the settings the launcher/environment did not already set (so the launcher's own variables win, and
// the same file works when p4au.exe is started directly). Graphics presets, scene scale, FPS, fullscreen, etc.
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
        if (GetEnvironmentVariableA(key, nullptr, 0) != 0) continue;  // already set by the launcher or environment
        if (_putenv_s(key, value) == 0) applied++;
    }
    std::fclose(f);
    if (applied) nx::log("config: %d NX_* settings from %s", applied, path.c_str());
}

int main() {
    load_pc_config();
    // A game should win against background browsers/Discord on a small laptop: without this the film's media thread
    // was regularly descheduled for 100-200 ms when the desktop was busy. NX_PRIORITY=normal|below|above|high.
    {
        DWORD pc = HIGH_PRIORITY_CLASS;
        if (const char* e = std::getenv("NX_PRIORITY")) {
            std::string s = e;
            for (char& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
            if (s == "normal") pc = NORMAL_PRIORITY_CLASS;
            else if (s == "below") pc = BELOW_NORMAL_PRIORITY_CLASS;
            else if (s == "above") pc = ABOVE_NORMAL_PRIORITY_CLASS;
        }
        SetPriorityClass(GetCurrentProcess(), pc);
    }
    nx::plat::start_memory_guard();  // before anything can grow: a leak must never freeze the machine (memguard_win.cpp)
    nx::controls_load(nx::plat::data_root());
    nx::log("controls: keyboard J%d (%zu bindings), gamepad J%d (keymap.txt/gamepad.txt/controls.txt)",
            nx::keyboard_slot(), nx::keymap_entries().size(), nx::gamepad_slot());
    SetUnhandledExceptionFilter(crash_handler);
    if (const char* t = std::getenv("NX_THROW_TRACE"); t && *t == '1') AddVectoredExceptionHandler(1, throw_tracer);
    if (const char* w = std::getenv("NX_WATCH_RW")) {
        for (const char* p = w; *p && g_rw_count < 4;) {
            char* end = nullptr;
            uint64_t a = std::strtoull(p, &end, 16);
            if (end == p) break;
            g_rw_watch[g_rw_count++] = a;
            nx::log("watching reads and writes of %llx", (unsigned long long)a);
            p = *end ? end + 1 : end;
        }
        AddVectoredExceptionHandler(1, rw_watch_handler);
        nx::plat::arm_rw_watches();
    }
    if (const char* w = std::getenv("NX_WATCH")) {
        g_watch = std::strtoull(w, nullptr, 16);
        AddVectoredExceptionHandler(1, watch_handler);
        arm_watch(GetCurrentThread());
        nx::log("watching writes to %llx", (unsigned long long)g_watch);
    }
    try {
        nx::boot();
    } catch (const nx::plat::AddressCollision& c) {
        relaunch_after_collision(c);
    } catch (const nx::LongJmp& j) {
        nx::fatal("longjmp to buffer %llx with no setjmp frame", (unsigned long long)j.buf);
    } catch (const std::exception& e) {
        nx::fatal("host exception: %s", e.what());
    }
    return 0;
}
