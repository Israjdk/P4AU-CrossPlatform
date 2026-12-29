// What the runtime needs from the host OS. platform_win.cpp and platform_android.cpp implement it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace nx::plat {

// NX_RELEASE (CMake option, the public build): no nx.log file in the data folder and none of the diagnostics a file
// there turns on (press, input_record.txt, live_flags, trace_draws, trace_tasks, dump_hud, dump_frames, dump_threads,
// profile, p5r_fps, watch/peek): a player's folder only holds the game data, the saves and config.txt. The log still
// goes to the system log (Android logcat).
#if defined(NX_RELEASE)
constexpr bool kDiagnostics = false;
#else
constexpr bool kDiagnostics = true;
#endif

// ---- memory: fixed-address reservations (guest pointers are host pointers) ----
// A guest range could not be reserved at its fixed address (on Windows a randomised DLL/ASLR image sometimes lands
// there). memory_init throws this before any thread or device exists; the Windows entry point relaunches itself.
struct AddressCollision {
    uint64_t addr, size;
    const char* what;
};
bool reserve(uint64_t addr, uint64_t size);  // exactly at addr, no access
bool commit(uint64_t addr, uint64_t size);   // read/write
void decommit(uint64_t addr, uint64_t size);

// ---- threads and time ----
using ThreadFn = void (*)(void*);
void start_thread(ThreadFn fn, void* arg, size_t stack_size);
// Highest usable address of this thread's stack, below its TLS/TCB (0 if unknown).
uint64_t thread_stack_top();
[[noreturn]] void exit_thread();
[[noreturn]] void exit_process(int code);
void sleep_ns(int64_t ns);
// Sleep until monotonic_ns() >= deadline_ns. Absolute timers where the platform has them (no accumulated wake drift).
void wait_until_ns(uint64_t deadline_ns);
void yield();
void set_thread_name(const char* name);
int64_t current_thread_id();  // the host OS thread id
// Samples the given threads (thread CPU time, 1 kHz) for `seconds`: host pc, a few host frames and the guest lr
// (read through guest_lr[k], the thread's x30). Writes one line per sample to `path`:
//   <tid> <guest lr> <module>:<offset> [<module>:<offset> ...]   (host pc first, then callers)
// False where not implemented.
bool profile(const int64_t* tids, const uint64_t* const* guest_lr, size_t count, int seconds, const std::string& path);  // the host thread's name (debuggers, profilers, top)
uint64_t monotonic_ns();

// ---- files ----
FILE* fopen_utf8(const std::string& path, const char* mode);
int64_t ftell64(FILE* f);
int fseek64(FILE* f, int64_t off, int origin);
// Positional read, safe with other threads reading the same FILE (no shared file position). Bytes read.
uint64_t read_at(FILE* f, int64_t off, void* buf, uint64_t size);
bool make_dirs(const std::string& path);

// ---- output ----
void log_line(const char* line);  // stderr / logcat
std::string data_root();
std::string setting(const std::string& key);  // a player setting: config.txt (Android), NX_<KEY> (PC); "" if unset          // where private/ lives ("private" on PC, the app's external files dir on Android)
// The device's language as "ll" or "ll-CC" (Android's locale, the Windows user locale, LANG); "" if unknown.
std::string system_language();

// ---- display, input, audio ----
void* create_window();       // native window handle for the Vulkan surface (HWND / ANativeWindow*), kept alive
void release_window(void* w);  // done with a handle from create_window
uint64_t window_generation();  // changes when the OS replaced the window (Android: app back from the background)
bool window_minimized();     // no surface to draw to (minimized / app in background)
void window_size(uint32_t& w, uint32_t& h);  // client size in pixels
void screen_size(uint32_t& w, uint32_t& h);  // the display's own size, landscape (Android; the window on PC)
// Desktop window mode from the F1 diagnostics panel (Android: no-op/false).
void toggle_fullscreen();
bool window_fullscreen();
// The render scale to use when the player sets none: 1 on fast GPUs, less on slower ones (Android).
float default_render_scale();

// NpadButton bits (Nintendo layout: A is the right face button, B the bottom one).
enum : uint64_t {
    kA = 1ull << 0, kB = 1ull << 1, kX = 1ull << 2, kY = 1ull << 3, kStickL = 1ull << 4, kStickR = 1ull << 5,
    kL = 1ull << 6, kR = 1ull << 7, kZL = 1ull << 8, kZR = 1ull << 9, kPlus = 1ull << 10, kMinus = 1ull << 11,
    kLeft = 1ull << 12, kUp = 1ull << 13, kRight = 1ull << 14, kDown = 1ull << 15,
    kStickLLeft = 1ull << 16, kStickLUp = 1ull << 17, kStickLRight = 1ull << 18, kStickLDown = 1ull << 19,
    kStickRLeft = 1ull << 20, kStickRUp = 1ull << 21, kStickRRight = 1ull << 22, kStickRDown = 1ull << 23,
};
constexpr int32_t kStickMax = 0x7FFF;

struct PadState {
    uint64_t buttons = 0;  // NpadButton bits (level: held right now)
    uint64_t buttons_edge = 0;  // NpadButton bits pressed this frame (edge: just went down)
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
};
// 0 Nintendo/Switch, 1 Xbox/PC, 2 PlayStation, 3 keyboard keycaps (Linux/Android generated atlas; no controller or
// physical keyboard active). NX_GAMEPAD_LAYOUT can force any of them.
int controller_layout();
void read_pad(PadState& p);  // player 1
// Player 2's own host pad (hid_input.h): the second XInput controller on Windows; true while it is connected. False
// elsewhere, where every host pad and the touch controls drive player 1 (input_script.cpp has that fallback).
bool read_pad2(PadState& p);
// Touch controls to draw over the picture (touch_layout.cpp, platform_android_input.cpp): shapes at x, y (0..1
// across the landscape screen), radius r (a fraction of its height), opacity alpha, a label drawn in the middle
// (touch_label(): up to six glyphs of kFont in tools/shaders/present/overlay.glsl; 0 none), and the look: style
// (TouchStyle), kind (TouchShape) and pressed (0/1). 0 shapes where nothing is drawn.
struct OverlayShape {
    float x, y, r, alpha;
    uint32_t label = 0;
    uint8_t style = 0;
    uint8_t kind = 0;
    uint8_t pressed = 0;
    float w = 0, h = 0;  // style 5 panel (fractions of picture width / height)
};
size_t touch_overlay(OverlayShape* out, size_t max);
// Performance hints (perf_hint.cpp; Android ADPF, nothing elsewhere): the calling thread takes part in making frames;
// a frame's work took `ns`.
void perf_hint_thread();
void perf_hint_frame(int64_t ns);
void gpu_turbo();  // NX_GPU_TURBO=1: the Adreno GPU at its highest clock (perf_hint.cpp; Android)
// Frame threads and present intervals (frame_stats.cpp): the cores they run on, their CPU time, NX_AFFINITY.
// role 0: the thread that replays and presents (frame_presented ticks it); 1: the game's main thread.
void frame_thread_tick(int role);
void frame_presented();  // after each present to the display
void place_fast_cores();  // Pin current thread to performance/big cores (frame_stats.cpp; Android)
// Linux: asks power-profiles-daemon for its performance profile for as long as this process lives (frame_stats.cpp).
void request_performance_profile();
// Write watches (write_watch.cpp; page protection, POSIX): add fails when unsupported or full; take re-arms and
// says whether the range was written since the last take; the crash handler calls fault first (true: handled).
bool write_watch_add(uint64_t addr, uint64_t size);
void write_watch_remove(uint64_t addr);
// lo/hi (optional): the written bytes as [lo, hi) from addr, page-rounded; [0, UINT64_MAX) when unknown, empty when none.
bool write_watch_take(uint64_t addr, uint64_t* lo = nullptr, uint64_t* hi = nullptr);
bool write_watch_fault(void* at);
// Before the host itself stores into watched memory: marks the watches written and unprotects their pages at once.
void write_watch_will_write(uint64_t addr, uint64_t size);
// NX_HEADLESS=1: no visible window (it is created hidden) and nothing presented; frames still render and
// NX_DUMP_FRAMES still writes them. For unattended test runs.
bool headless();
// Ends the process when its memory footprint passes NX_MEM_LIMIT_GB (default 8); logs it every 30 s (macOS).
void start_memory_guard();
// How much of [from, to) (monotonic ns) the memory guard spent reading (memguard_android.cpp; 0 elsewhere).
uint64_t memguard_overlap_ns(uint64_t from, uint64_t to);
// The calling thread's CPU time, page faults (major, minor) and context switches (voluntary, involuntary)
// (frame_stats.cpp; Linux and Android, zeros elsewhere).
void thread_counters(uint64_t& cpu_ns, long faults[2], long switches[2]);
void input_script(PadState& p, int player = 0);
// Native text entry for the HLE nn::swkbd::ShowKeyboard: host dialog on Linux, Android soft keyboard on the phone.
// Returns true on confirm with `out` as UTF-8, false on cancel. An empty title/hint is allowed.
bool text_input(const std::string& title, const std::string& hint, const std::string& initial, int max_len,
                bool password, std::string& out);
// Begin/end host text capture for the in-game text prompt overlay (Linux SDL keyboard; Android IME without a dialog).
bool text_overlay_platform_begin(const std::string& title, const std::string& hint, const std::string& initial,
                                 int max_len, bool password);
void text_overlay_platform_end();
#if defined(__ANDROID__)
void text_overlay_android_delete();  // remove the last character from the Android prompt's EditText
void text_overlay_android_set_text(const std::string& text);  // sync the prompt's EditText to this text
#endif

// Audio: s16 stereo 48 kHz. `done` is called (on any thread) when a submitted buffer has been played.
using AudioDone = void (*)(void* ctx);
bool audio_open(AudioDone done);
bool audio_submit(const void* data, size_t bytes, void* ctx);  // false: no device (caller paces itself)
uint32_t audio_queued();
void audio_pause(bool paused);  // app in the background
// Sound later than the game mixes it, by `ms`, so it stays with the picture when frames are slow (Android; elsewhere
// nothing). The game's buffers still come back at the real-time rate.
void audio_set_delay_ms(uint32_t ms);
// The sound's latency as measured (Android: AAudio's timestamps): from a buffer handed to audio_submit to its first
// frame at the speaker, ns, smoothed, the delay above included; 0 while unknown, and elsewhere.
uint64_t audio_latency_ns();
// Counters from the AAudio path (platform_android_audio.cpp): ring occupancy at the callback, submits truncated by
// the ring, the most buffers pending at once, and measure_latency outcomes. Defined on Android only.
struct AudioDiagnostics {
    uint64_t ring_min = 0, ring_max = 0;
    uint64_t truncations = 0, max_pending = 0;
    uint64_t latency_ok = 0, latency_early = 0;
};
#if defined(__ANDROID__)
AudioDiagnostics audio_diagnostics();
#else
inline AudioDiagnostics audio_diagnostics() { return {}; }
#endif

// Vulkan: the loader's vkGetInstanceProcAddr and the surface extension of this platform.
void* vulkan_get_instance_proc_addr();
const char* vulkan_surface_extension();
// Creates the platform surface for `native_window` (VkInstance, VkSurfaceKHR*), returns a VkResult.
int vulkan_create_surface(void* instance, void* native_window, uint64_t* surface, void* gipa);

}  // namespace nx::plat
