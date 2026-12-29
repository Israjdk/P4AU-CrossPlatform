#include <cstdlib>
// Android host (NativeActivity): memory (mmap at fixed addresses), pthreads, the app's window (ANativeWindow),
// game controllers + touch, AAudio, the Vulkan loader and android surface, a signal crash handler and
// android_main. Game data lives in the app's external files dir (see docs/ANDROID.md):
//   <files>/analysis/{main,sdk}.bin   module images (tools/nso2bin.py)
//   <files>/extract/romfs/...         the RomFS
//   <files>/user/...                  saves
//   <files>/config.txt                optional: resolution=WxH
#include <aaudio/AAudio.h>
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
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include <nx/game.h>
#include <nx/runtime.h>

#include "controller_icons.h"
#include "kernel.h"
#include "platform.h"
#include "inline_text.h"
#include "platform_android.h"
#include "touch_layout.h"

// Android input: game controllers and touch (split from platform_android.cpp).
namespace nx::plat {

std::atomic<int> g_android_pad_layout{0};
std::atomic<bool> g_android_pad_connected{false};
std::atomic<bool> g_android_keyboard_active{false};

int controller_layout() {
    const int o = controller_layout_override();
    if (o >= 0) return o;
    if (g_android_pad_connected.load(std::memory_order_relaxed))
        return g_android_pad_layout.load(std::memory_order_relaxed);
    return g_android_keyboard_active.load(std::memory_order_relaxed) ? 3 : 0;
}

// ---- input: game controllers + touch --------------------------------------------------------------------------
// Touch: left half = virtual stick (relative to where the finger went down); right half = four buttons in a
// diamond around the thumb (Y attack up-left, X special up-right, B dash down-left, A interact down-right), top
// corners L / R, top centre +. Games with a drawn layout (touch_layout.cpp) use its buttons instead, and may make the
// rest of the right half a second stick (P5R: the camera).

namespace {
std::mutex g_in;
PadState g_pads[2];        // physical controller slots (P1, P2) keyed by Android InputDevice id
PadState g_kbd_buttons;    // non-gamepad keyboard / system buttons (routed to P1)
int32_t g_pad_dev[2] = {-1, -1};
JavaVM* g_vm = nullptr;
jclass g_input_dev_cls = nullptr;
jmethodID g_get_dev_mid = nullptr;
jmethodID g_get_dev_ids_mid = nullptr;
jmethodID g_get_name_mid = nullptr;
jmethodID g_get_sources_mid = nullptr;
bool g_layout_polled = false;

void init_jni(android_app* app) {
    if (g_get_dev_mid || !app || !app->activity || !app->activity->vm) return;
    g_vm = app->activity->vm;
    JNIEnv* env = nullptr;
    bool attached = false;
    jint st = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return;
        attached = true;
    } else if (st != JNI_OK || !env) {
        return;
    }
    jclass cls = env->FindClass("android/view/InputDevice");
    if (cls) {
        g_input_dev_cls = static_cast<jclass>(env->NewGlobalRef(cls));
        g_get_dev_mid = env->GetStaticMethodID(g_input_dev_cls, "getDevice", "(I)Landroid/view/InputDevice;");
        g_get_dev_ids_mid = env->GetStaticMethodID(g_input_dev_cls, "getDeviceIds", "()[I");
        g_get_name_mid = env->GetMethodID(g_input_dev_cls, "getName", "()Ljava/lang/String;");
        g_get_sources_mid = env->GetMethodID(g_input_dev_cls, "getSources", "()I");
        env->DeleteLocalRef(cls);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (attached) g_vm->DetachCurrentThread();
}

// The HUD and bindings follow the controller in use: PlayStation -> 2, Xbox/generic -> 1, none or Nintendo -> 0.
// Android's InputDevice gives us the connected pads even before the first button is pressed.
void poll_pad_layout() {
    if (!g_vm || !g_input_dev_cls || !g_get_dev_ids_mid || !g_get_dev_mid) return;
    JNIEnv* env = nullptr;
    bool attached = false;
    jint st = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return;
        attached = true;
    } else if (st != JNI_OK || !env) {
        return;
    }
    int chosen_id = -1, chosen_kind = -1, backup_id = -1, backup_kind = -1;
    std::string chosen_name, backup_name;
    jintArray ids = static_cast<jintArray>(env->CallStaticObjectMethod(g_input_dev_cls, g_get_dev_ids_mid));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        ids = nullptr;
    }
    if (ids) {
        const jsize n = env->GetArrayLength(ids);
        std::vector<jint> arr(size_t(n > 0 ? n : 0));
        if (n > 0) env->GetIntArrayRegion(ids, 0, n, arr.data());
        for (jint id : arr) {
            jobject dev = env->CallStaticObjectMethod(g_input_dev_cls, g_get_dev_mid, id);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                if (dev) env->DeleteLocalRef(dev);
                continue;
            }
            if (!dev) continue;
            bool is_pad = true;
            if (g_get_sources_mid) {
                jint src = env->CallIntMethod(dev, g_get_sources_mid);
                if (env->ExceptionCheck()) {
                    env->ExceptionClear();
                } else if ((src & AINPUT_SOURCE_GAMEPAD) != AINPUT_SOURCE_GAMEPAD &&
                           (src & AINPUT_SOURCE_JOYSTICK) != AINPUT_SOURCE_JOYSTICK &&
                           (src & AINPUT_SOURCE_DPAD) != AINPUT_SOURCE_DPAD) {
                    is_pad = false;
                }
            }
            if (!is_pad) {
                env->DeleteLocalRef(dev);
                continue;
            }
            std::string name;
            if (g_get_name_mid) {
                jstring js = static_cast<jstring>(env->CallObjectMethod(dev, g_get_name_mid));
                if (env->ExceptionCheck()) {
                    env->ExceptionClear();
                    js = nullptr;
                }
                if (js) {
                    const char* s = env->GetStringUTFChars(js, nullptr);
                    if (s) {
                        name = s;
                        env->ReleaseStringUTFChars(js, s);
                    }
                    env->DeleteLocalRef(js);
                }
            }
            env->DeleteLocalRef(dev);
            int kind = controller_layout_from_name(name.c_str());
            if (kind < 0) kind = 1;  // generic controller: Xbox/PC labels
            if (id == g_pad_dev[0]) {
                chosen_id = id, chosen_kind = kind, chosen_name = name;
                break;
            }
            if (id == g_pad_dev[1]) {
                backup_id = id, backup_kind = kind, backup_name = name;
            } else if (chosen_id < 0) {
                chosen_id = id, chosen_kind = kind, chosen_name = name;
            }
        }
        env->DeleteLocalRef(ids);
    }
    if (chosen_id < 0 && backup_id >= 0) {
        chosen_id = backup_id, chosen_kind = backup_kind, chosen_name = backup_name;
    }
    const bool connected = chosen_id >= 0;
    const int layout = connected ? chosen_kind : 0;
    g_android_pad_connected.store(connected, std::memory_order_relaxed);
    const int prev = g_android_pad_layout.exchange(layout, std::memory_order_relaxed);
    if (prev != layout || !g_layout_polled) {
        g_layout_polled = true;
        log("hid: controller %s (%d: %s)%s%s", connected ? "connected" : "none", layout,
            layout == 2 ? "PlayStation" : layout == 1 ? "Xbox/PC" : "Nintendo/Switch", chosen_name.empty() ? "" : ": ",
            chosen_name.c_str());
    }
    if (attached) g_vm->DetachCurrentThread();
}

bool device_connected(int32_t dev_id) {
    if (dev_id < 0 || !g_vm || !g_input_dev_cls || !g_get_dev_mid) return dev_id >= 0;
    JNIEnv* env = nullptr;
    bool attached = false;
    jint st = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return true;
        attached = true;
    } else if (st != JNI_OK || !env) {
        return true;
    }
    jobject dev = env->CallStaticObjectMethod(g_input_dev_cls, g_get_dev_mid, static_cast<jint>(dev_id));
    bool ok = dev != nullptr;
    if (dev) env->DeleteLocalRef(dev);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        ok = true;
    }
    if (attached) g_vm->DetachCurrentThread();
    return ok;
}

int slot_for_device(int32_t dev, bool can_claim) {
    if (dev == g_pad_dev[0]) return 0;
    if (dev == g_pad_dev[1]) return 1;
    if (!can_claim || dev < 0) return -1;
    if (g_pad_dev[0] < 0 || !device_connected(g_pad_dev[0])) {
        g_pad_dev[0] = dev;
        g_pads[0] = PadState{};
        log("hid: android pad 1 claimed device %d", dev);
        return 0;
    }
    if (g_pad_dev[1] < 0 || !device_connected(g_pad_dev[1])) {
        g_pad_dev[1] = dev;
        g_pads[1] = PadState{};
        log("hid: android pad 2 claimed device %d (pad 1 is %d)", dev, g_pad_dev[0]);
        return 1;
    }
    return -1;
}
enum Stick : uint8_t { kNoStick, kLeftStick, kRightStick };
struct Touch {
    int32_t id;
    float x0, y0, x, y;
    Stick stick;
    uint64_t button;
    int button_index;  // piece in touch_buttons() (highlight; a macro lights only itself)
    uint64_t down_ns;
    bool dpad;
};
std::vector<Touch> g_touches;
// A quick tap still reaches the game: a button let go sooner than kMinHoldNs after it went down stays held until
// then, unless tapped again (so fast button mashing always registers distinct presses).
struct Latch {
    uint64_t button;
    int button_index;
    uint64_t until_ns;
};
std::vector<Latch> g_latched;
constexpr uint64_t kMinHoldNs = 25'000'000;

void release_touch(const Touch& t, uint64_t now) {
    if (t.button && now < t.down_ns + kMinHoldNs)
        g_latched.push_back({t.button, t.button_index, t.down_ns + kMinHoldNs});
}
float g_w = 1, g_h = 1;
bool g_gamepad = false;  // the last input came from a controller: the drawn touch controls hide
uint64_t g_last_touch_ns = 0;  // the drawn controls dim after kTouchIdleNs without a touch
constexpr uint64_t kTouchIdleNs = 8'000'000'000;
// Fixed-stick double-tap dash (NX_TOUCH_STICK_FIXED): two taps on the same side of the stick (left or right of its
// fixed centre) start a short synthetic left-stick double tap in that direction, so the game's dash triggers even
// without dragging the stick. Vertical input (jump) keeps its normal behaviour.
int g_stick_tap_side = 0;
uint64_t g_stick_tap_ns = 0;
int g_dash_side = 0;
uint64_t g_dash_start_ns = 0;
constexpr uint64_t kDashTapWindowNs = 320'000'000;
constexpr uint64_t kDashPress1Ns = 50'000'000;
constexpr uint64_t kDashGapEndNs = 84'000'000;
constexpr uint64_t kDashTotalNs = 184'000'000;

float stick_sens() {
    static const float s = [] {
        const char* e = std::getenv("NX_STICK_SENSITIVITY");
        int v = e ? std::atoi(e) : 100;
        if (v < 25) v = 25;
        if (v > 300) v = 300;
        return float(v) / 100.0f;
    }();
    return s;
}

float camera_sens() {
    static const float s = [] {
        const char* e = std::getenv("NX_CAMERA_SENSITIVITY");
        int v = e ? std::atoi(e) : 100;
        if (v < 25) v = 25;
        if (v > 300) v = 300;
        return float(v) / 100.0f;
    }();
    return s;
}

uint64_t key_to_button(int32_t k) {
    if (controller_layout() != 0) {
        switch (k) {
            case AKEYCODE_BUTTON_A:
            case AKEYCODE_BUTTON_3: return kA;  // bottom face button (Cross / A)
            case AKEYCODE_BUTTON_B:
            case AKEYCODE_BUTTON_2: return kB;  // right face button (Circle / B)
            case AKEYCODE_BUTTON_X:
            case AKEYCODE_BUTTON_4: return kX;  // left face button (Square / X)
            case AKEYCODE_BUTTON_Y:
            case AKEYCODE_BUTTON_1: return kY;  // top face button (Triangle / Y)
            default: break;
        }
    } else {
        switch (k) {
            case AKEYCODE_BUTTON_A:
            case AKEYCODE_BUTTON_3: return kB;  // bottom face button = Nintendo B
            case AKEYCODE_BUTTON_B:
            case AKEYCODE_BUTTON_2: return kA;  // right face button = Nintendo A
            case AKEYCODE_BUTTON_X:
            case AKEYCODE_BUTTON_4: return kY;  // left face button = Nintendo Y
            case AKEYCODE_BUTTON_Y:
            case AKEYCODE_BUTTON_1: return kX;  // top face button = Nintendo X
            default: break;
        }
    }
    switch (k) {
        case AKEYCODE_BUTTON_L1:
        case AKEYCODE_BUTTON_7: return kL;
        case AKEYCODE_BUTTON_R1:
        case AKEYCODE_BUTTON_8: return kR;
        case AKEYCODE_BUTTON_L2:
        case AKEYCODE_BUTTON_5:
        case AKEYCODE_BUTTON_C: return kZL;
        case AKEYCODE_BUTTON_R2:
        case AKEYCODE_BUTTON_6:
        case AKEYCODE_BUTTON_Z: return kZR;
        case AKEYCODE_BUTTON_START:
        case AKEYCODE_BUTTON_10:
        case AKEYCODE_BUTTON_MODE: return kPlus;
        case AKEYCODE_BUTTON_SELECT:
        case AKEYCODE_BUTTON_9: return kMinus;
        case AKEYCODE_BUTTON_THUMBL:
        case AKEYCODE_BUTTON_11: return kStickL;
        case AKEYCODE_BUTTON_THUMBR:
        case AKEYCODE_BUTTON_12: return kStickR;
        case AKEYCODE_DPAD_LEFT: return kLeft;
        case AKEYCODE_DPAD_UP: return kUp;
        case AKEYCODE_DPAD_RIGHT: return kRight;
        case AKEYCODE_DPAD_DOWN: return kDown;
        case AKEYCODE_BACK: return kMinus;
        // Physical keyboard: same defaults as PC (WASD/arrows, Space, Shift, J/K, Q/E, Z/C, Enter, Esc).
        case AKEYCODE_W: return kUp;
        case AKEYCODE_S: return kDown;
        case AKEYCODE_A: return kLeft;
        case AKEYCODE_D: return kRight;
        case AKEYCODE_J: return kX;
        case AKEYCODE_K: return kY;
        case AKEYCODE_Q: return kL;
        case AKEYCODE_E: return kR;
        case AKEYCODE_Z: return kZL;
        case AKEYCODE_C: return kZR;
        case AKEYCODE_SHIFT_LEFT: case AKEYCODE_SHIFT_RIGHT: return kB;
        // A keyboard follows the PC keymap shown by the generated HUD keycaps: Space = A, Shift = B, Enter = +,
        // Escape = - (and D-pad center still confirms). Some tablets keep BUTTON_B for their stylus.
        case AKEYCODE_SPACE: case AKEYCODE_DPAD_CENTER: return kA;
        case AKEYCODE_ENTER: case AKEYCODE_NUMPAD_ENTER: return kPlus;
        case AKEYCODE_ESCAPE: return kMinus;
        default: return 0;
    }
}

uint64_t touch_button(float x, float y) {
    float nx_ = x / g_w, ny = y / g_h;
    if (ny < 0.2f) return nx_ < 0.6f ? (nx_ < 0.45f ? kL : kPlus) : (nx_ > 0.85f ? kR : kZR);
    bool up = ny < 0.6f, right = nx_ > 0.8f;
    if (up) return right ? kX : kY;
    return right ? kA : kB;
}

}  // namespace

int32_t on_input(android_app* app, AInputEvent* e) {
    std::lock_guard lk(g_in);
    init_jni(app);
    int32_t type = AInputEvent_getType(e);
    int32_t src = AInputEvent_getSource(e);
    int32_t dev = AInputEvent_getDeviceId(e);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        const int32_t volume_key = AKeyEvent_getKeyCode(e);
        if (volume_key == AKEYCODE_VOLUME_UP || volume_key == AKEYCODE_VOLUME_DOWN) {
            if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN && app && app->activity && app->activity->vm) {
                JavaVM* vm = app->activity->vm;
                JNIEnv* env = nullptr;
                bool attached = false;
                jint st = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
                if (st == JNI_EDETACHED) {
                    if (vm->AttachCurrentThread(&env, nullptr) == JNI_OK && env) attached = true;
                } else if (st != JNI_OK) {
                    env = nullptr;
                }
                if (env) {
                    jstring service = env->NewStringUTF("audio");
                    jclass act_cls = env->GetObjectClass(app->activity->clazz);
                    jmethodID get_service = act_cls ? env->GetMethodID(act_cls,
                            "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;") : nullptr;
                    jobject am = get_service ? env->CallObjectMethod(app->activity->clazz, get_service, service) : nullptr;
                    if (am && !env->ExceptionCheck()) {
                        jclass am_cls = env->GetObjectClass(am);
                        jmethodID adjust = env->GetMethodID(am_cls, "adjustStreamVolume", "(III)V");
                        if (adjust)
                            env->CallVoidMethod(am, adjust, 3 /*STREAM_MUSIC*/,
                                                volume_key == AKEYCODE_VOLUME_UP ? 1 : -1, 1 /*SHOW_UI*/);
                        if (env->ExceptionCheck()) env->ExceptionClear();
                        if (am_cls) env->DeleteLocalRef(am_cls);
                        env->DeleteLocalRef(am);
                    }
                    if (act_cls) env->DeleteLocalRef(act_cls);
                    if (service) env->DeleteLocalRef(service);
                    if (env->ExceptionCheck()) env->ExceptionClear();
                    if (attached) vm->DetachCurrentThread();
                }
            }
            return 1;
        }
        // Compare the full source type: every input source has the low CLASS_BUTTON bit (0x1), so testing
        // `src & (GAMEPAD|JOYSTICK|DPAD)` wrongly classified ordinary keyboards (0x101) as gamepads too.
        const bool is_pad_src = (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD ||
                                (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK ||
                                (src & AINPUT_SOURCE_DPAD) == AINPUT_SOURCE_DPAD;
        if (is_pad_src && dev != g_pad_dev[0] && dev != g_pad_dev[1]) poll_pad_layout();
        if (!is_pad_src) {
            // Android: no PC-keyboard-to-gamepad emulation. Swallow keyboard/IME key events so they never reach the
            // game or the system default handling (which closed the soft keyboard on Shift). Back cancels the chat
            // prompt when one is open, and is forwarded as Minus to the game otherwise.
            const int32_t kc = AKeyEvent_getKeyCode(e);
            if (kc == AKEYCODE_BACK && nx::inline_text::active()) {
                if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN) nx::inline_text::cancel();
                return 1;
            }
            // Backspace/Delete from the Android keyboard: delete the last character from the prompt's hidden
            // EditText (some IMEs send a key event instead of an InputConnection deletion; the event must not be
            // passed to the game).
            if (nx::inline_text::active() && (kc == AKEYCODE_DEL || kc == AKEYCODE_FORWARD_DEL)) {
                if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN) {
                    nx::inline_text::backspace();
                    text_overlay_android_set_text(nx::inline_text::current_text());
                }
                return 1;
            }
            if (kc != AKEYCODE_BACK) return 1;
        }
        if (nx::inline_text::active() && is_pad_src) {
            // While the chat prompt is open only the controller's A/B face buttons are meaningful (read_pad
            // turns their edges into accept/cancel); ignore every other pad/key code.
            const int32_t kc = AKeyEvent_getKeyCode(e);
            if (!(kc == AKEYCODE_BUTTON_A || kc == AKEYCODE_BUTTON_B || kc == AKEYCODE_BUTTON_2 ||
                  kc == AKEYCODE_BUTTON_3))
                return 1;
        }
        uint64_t b = key_to_button(AKeyEvent_getKeyCode(e));
        if (!b) return 0;
        int32_t action = AKeyEvent_getAction(e);
        if (!is_pad_src) {
            g_android_keyboard_active.store(true, std::memory_order_relaxed);
            g_gamepad = false;
            if (action == AKEY_EVENT_ACTION_DOWN)
                g_kbd_buttons.buttons |= b;
            else if (action == AKEY_EVENT_ACTION_UP)
                g_kbd_buttons.buttons &= ~b;
            return 1;
        }
        int slot = slot_for_device(dev, action == AKEY_EVENT_ACTION_DOWN);
        if (slot < 0) return 0;
        g_android_keyboard_active.store(false, std::memory_order_relaxed);
        g_gamepad = true;
        if (action == AKEY_EVENT_ACTION_DOWN)
            g_pads[slot].buttons |= b;
        else if (action == AKEY_EVENT_ACTION_UP)
            g_pads[slot].buttons &= ~b;
        return 1;
    }
    if (type != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) {
        // Radial 2D deadzone so circular physical sticks still reach 100% magnitude on diagonals.
        auto stick_axes = [&](int32_t ax, int32_t ay, int32_t& out_x, int32_t& out_y) {
            float x = AMotionEvent_getAxisValue(e, ax, 0);
            float y = -AMotionEvent_getAxisValue(e, ay, 0);
            constexpr float kDeadzone = 0.12f;
            constexpr float kOuter = 0.95f;
            float mag = std::hypot(x, y);
            if (mag <= kDeadzone) {
                out_x = 0;
                out_y = 0;
                return;
            }
            float scaled = std::min(1.0f, (mag - kDeadzone) / (kOuter - kDeadzone));
            float inv = scaled / mag;
            out_x = int32_t(std::clamp(x * inv, -1.f, 1.f) * kStickMax);
            out_y = int32_t(std::clamp(y * inv, -1.f, 1.f) * kStickMax);
        };
        int32_t lx = 0, ly = 0, rx = 0, ry = 0;
        stick_axes(AMOTION_EVENT_AXIS_X, AMOTION_EVENT_AXIS_Y, lx, ly);
        stick_axes(AMOTION_EVENT_AXIS_Z, AMOTION_EVENT_AXIS_RZ, rx, ry);
        if (!rx && !ry) stick_axes(AMOTION_EVENT_AXIS_RX, AMOTION_EVENT_AXIS_RY, rx, ry);
        float hx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0);
        float hy = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0);
        uint64_t motion_btns = 0;
        if (hx < -0.5f) motion_btns |= kLeft;
        if (hx > 0.5f) motion_btns |= kRight;
        if (hy < -0.5f) motion_btns |= kUp;
        if (hy > 0.5f) motion_btns |= kDown;
        if (AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_LTRIGGER, 0) > 0.4f ||
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_BRAKE, 0) > 0.4f)
            motion_btns |= kZL;
        if (AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RTRIGGER, 0) > 0.4f ||
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_GAS, 0) > 0.4f)
            motion_btns |= kZR;
        const bool active = (lx || ly || rx || ry || motion_btns != 0);
        int slot = slot_for_device(dev, active);
        if (slot < 0) return 0;
        g_android_keyboard_active.store(false, std::memory_order_relaxed);
        g_gamepad = true;
        PadState& dst = g_pads[slot];
        dst.lx = lx;
        dst.ly = ly;
        dst.rx = rx;
        dst.ry = ry;
        dst.buttons = (dst.buttons & ~(kLeft | kRight | kUp | kDown | kZL | kZR)) | motion_btns;
        return 1;
    }
    if ((src & AINPUT_SOURCE_TOUCHSCREEN) != AINPUT_SOURCE_TOUCHSCREEN) return 0;
    if (!touch_enabled()) return 0;  // NX_TOUCH_SHOW=0
    int32_t action = AMotionEvent_getAction(e);
    int32_t kind = action & AMOTION_EVENT_ACTION_MASK;
    size_t index = size_t((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    const uint64_t now = monotonic_ns();
    g_last_touch_ns = now;
    if (ANativeWindow* w = android_window()) {
        g_w = float(ANativeWindow_getWidth(w));
        g_h = float(ANativeWindow_getHeight(w));
    }
    if (kind == AMOTION_EVENT_ACTION_DOWN || kind == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        float x = AMotionEvent_getX(e, index), y = AMotionEvent_getY(e, index);
        g_android_keyboard_active.store(false, std::memory_order_relaxed);
        g_gamepad = false;
        const bool drawn = touch_has_layout();
        if (drawn) {  // a drawn layout (touch_layout.cpp): its buttons first, the rest of the left half is the stick
            TouchHit hit = touch_hit(x / g_w, y / g_h, g_w / g_h);
            const uint64_t b = hit.buttons;
            if (b) {
                g_latched.erase(std::remove_if(g_latched.begin(), g_latched.end(),
                                               [&](const Latch& l) { return (l.button & b) != 0; }),
                                g_latched.end());
            }
            bool left = !b && touch_stick_side(x / g_w);
            Stick stick = b ? kNoStick : left ? kLeftStick : touch_right_stick() ? kRightStick : kNoStick;
            if (stick == kLeftStick && touch_stick_fixed()) {
                float sx, sy, sr;
                touch_stick_rest(sx, sy, sr);
                const float dx = x - sx * g_w, dy = y - sy * g_h, band = sr * g_h * 0.18f;
                // Only the left/right sides of the stick (not its up/jump area) count for a dash.
                const int side = std::abs(dx) > std::abs(dy) && std::abs(dx) > band ? (dx < 0 ? -1 : 1) : 0;
                if (side != 0) {
                    if (g_stick_tap_side == side && now - g_stick_tap_ns <= kDashTapWindowNs) {
                        g_dash_side = side;
                        g_dash_start_ns = now;
                        g_stick_tap_side = 0;
                        g_stick_tap_ns = 0;
                    } else {
                        g_stick_tap_side = side;
                        g_stick_tap_ns = now;
                    }
                } else {
                    g_stick_tap_side = 0;
                    g_stick_tap_ns = 0;
                }
            }
            if (b || stick)
                g_touches.push_back({AMotionEvent_getPointerId(e, index), x, y, x, y, stick, b, hit.index, now,
                                     hit.dpad});
        } else {
            bool left = x < g_w * 0.5f;
            uint64_t b = left ? 0 : touch_button(x, y);
            g_touches.push_back({AMotionEvent_getPointerId(e, index), x, y, x, y, left ? kLeftStick : kNoStick,
                                 b, -1, now, false});
        }
    } else if (kind == AMOTION_EVENT_ACTION_UP || kind == AMOTION_EVENT_ACTION_POINTER_UP ||
               kind == AMOTION_EVENT_ACTION_CANCEL) {
        int32_t id = AMotionEvent_getPointerId(e, index);
        const bool all = kind == AMOTION_EVENT_ACTION_UP || kind == AMOTION_EVENT_ACTION_CANCEL;
        g_touches.erase(std::remove_if(g_touches.begin(), g_touches.end(),
                                       [&](const Touch& t) {
                                           if (!all && t.id != id) return false;
                                           release_touch(t, now);
                                           return true;
                                       }),
                        g_touches.end());
    } else if (kind == AMOTION_EVENT_ACTION_MOVE) {
        size_t drawn = 0;
        const TouchButton* btns = touch_buttons(drawn);
        for (size_t k = 0; k < AMotionEvent_getPointerCount(e); k++) {
            int32_t id = AMotionEvent_getPointerId(e, k);
            for (auto& t : g_touches)
                if (t.id == id) {
                    t.x = AMotionEvent_getX(e, k);
                    t.y = AMotionEvent_getY(e, k);
                    if (touch_has_layout() && t.stick == kNoStick) {
                        TouchHit hit = touch_hit(t.x / g_w, t.y / g_h, g_w / g_h);
                        if (t.dpad) {
                            constexpr uint64_t kDpadMask = kUp | kDown | kLeft | kRight;
                            if (hit.dpad) {
                                t.button = hit.buttons & kDpadMask;
                                t.button_index = hit.index;
                            } else {
                                float cx = 0, cy = 0;
                                int dn = 0;
                                for (size_t bi = 0; bi < drawn; bi++)
                                    if (btns[bi].shape == kShapeDpad)
                                        cx += btns[bi].x, cy += btns[bi].y, dn++;
                                if (dn > 0) {
                                    cx /= dn, cy /= dn;
                                    float dx = (t.x / g_w - cx) * (g_w / g_h), dy = t.y / g_h - cy;
                                    float dist = std::hypot(dx, dy);
                                    if (dist > 0.02f && dist < 0.22f) {
                                        uint64_t dir = 0;
                                        if (dx > 0.38f * dist) dir |= kRight;
                                        else if (dx < -0.38f * dist) dir |= kLeft;
                                        if (dy > 0.38f * dist) dir |= kDown;
                                        else if (dy < -0.38f * dist) dir |= kUp;
                                        if (dir) t.button = dir, t.button_index = -1;
                                    }
                                }
                            }
                        } else if (hit.index >= 0) {
                            t.button = hit.buttons;
                            t.button_index = hit.index;
                        }
                    }
                }
        }
    }
    return 1;
}

bool headless() {  // NX_HEADLESS (platform.h)
    static const bool on = std::getenv("NX_HEADLESS") != nullptr;
    return on;
}

void read_pad(PadState& p) {
    std::lock_guard lk(g_in);
    static uint64_t next_layout_poll = 0;
    const uint64_t now_ns = monotonic_ns();
    if (now_ns >= next_layout_poll) {
        next_layout_poll = now_ns + 1'000'000'000ull;
        poll_pad_layout();
    }
    p.buttons |= g_pads[0].buttons | g_kbd_buttons.buttons;
    if (g_pads[0].lx || g_pads[0].ly) {
        p.lx = g_pads[0].lx;
        p.ly = g_pads[0].ly;
    }
    p.rx = g_pads[0].rx;
    p.ry = g_pads[0].ry;
    float rest_x = 0, rest_y = 0, rest_r = kStickRing;
    touch_stick_rest(rest_x, rest_y, rest_r);
    const float radius = std::max(1.f, g_h * rest_r);  // the stick's travel matches the ring the editor drew
    const uint64_t now = monotonic_ns();
    g_latched.erase(std::remove_if(g_latched.begin(), g_latched.end(), [&](const Latch& l) { return now >= l.until_ns; }),
                    g_latched.end());
    for (const auto& l : g_latched) p.buttons |= l.button;
    const bool stick_fixed = touch_stick_fixed();
    for (const auto& t : g_touches) {
        float dx, dy;
        if (t.stick == kLeftStick && stick_fixed) {
            // The stick stays at its ring's place: the touch is an offset from that fixed centre (clamped to the ring).
            dx = (t.x - rest_x * g_w) / radius;
            dy = (t.y - rest_y * g_h) / radius;
            const float len = std::hypot(dx, dy);
            if (len > 1.0f) dx /= len, dy /= len;
        } else {
            dx = (t.x - t.x0) / radius;
            dy = (t.y - t.y0) / radius;
        }
        if (t.stick == kLeftStick) {
            float sx = dx * stick_sens();
            float sy = -dy * stick_sens();
            p.lx = int32_t(std::clamp(sx, -1.f, 1.f) * kStickMax);
            p.ly = int32_t(std::clamp(sy, -1.f, 1.f) * kStickMax);
            // A drawn layout's stick pushed nearly all the way may hold a button too (Wonder: Y, dash), so running
            // needs no second thumb on the right side.
            if (touch_has_layout() && std::abs(dx) > 0.85f) p.buttons |= touch_stick_full_button();
        } else if (t.stick == kRightStick) {
            float sx = dx * camera_sens();
            float sy = -dy * camera_sens();
            p.rx = int32_t(std::clamp(sx, -1.f, 1.f) * kStickMax);
            p.ry = int32_t(std::clamp(sy, -1.f, 1.f) * kStickMax);
        } else {
            p.buttons |= t.button;
        }
    }
    if (g_dash_side) {
        const uint64_t t = now - g_dash_start_ns;
        if (t >= kDashTotalNs) {
            g_dash_side = 0;
        } else {
            const bool press = t < kDashPress1Ns || (t >= kDashGapEndNs && t < kDashTotalNs);
            p.lx = press ? int32_t(g_dash_side * kStickMax) : 0;
            p.ly = 0;
        }
    }
    static bool overlay_was = false;
    static uint64_t overlay_prev = 0;
    if (nx::inline_text::active()) {
        // Only the physical controller's own buttons confirm (A) / cancel (B) the chat prompt. Touch controls and
        // any keyboard/IME key events must never confirm or cancel it (some Android keys used to close the prompt).
        const uint64_t raw = g_pads[0].buttons;
        if (!overlay_was) {
            overlay_was = true;
            overlay_prev = raw;
        }
        const uint64_t edge = raw & ~overlay_prev;
        overlay_prev = raw;
        if (edge & kA) nx::inline_text::submit();
        if (edge & kB) nx::inline_text::cancel();
        p = PadState{};  // the game does not see input while the chat prompt is open
        return;
    }
    overlay_was = false;
    input_script(p);  // NX_INPUT_SCRIPT (config.txt): scripted runs on the phone, as on the Mac
}

bool read_pad2(PadState& p) {
    static uint64_t next_check_ns = 0;
    std::lock_guard lk(g_in);
    if (g_pad_dev[1] < 0) return false;
    const uint64_t now = monotonic_ns();
    if (now >= next_check_ns) {
        next_check_ns = now + 2'000'000'000ull;
        if (!device_connected(g_pad_dev[1])) {
            log("hid: android pad 2 disconnected (device %d)", g_pad_dev[1]);
            g_pad_dev[1] = -1;
            g_pads[1] = PadState{};
            return false;
        }
    }
    p.buttons |= g_pads[1].buttons;
    if (g_pads[1].lx || g_pads[1].ly) {
        p.lx = g_pads[1].lx;
        p.ly = g_pads[1].ly;
    }
    p.rx = g_pads[1].rx;
    p.ry = g_pads[1].ry;
    input_script(p, 1);  // NX_INPUT_SCRIPT_P2
    return true;
}

// The drawn layout's buttons (pressed ones stand out) and the stick under the thumb; nothing while a controller is
// in use or for games without a drawn layout. The style comes from NX_TOUCH_STYLE (touch_layout.cpp).
size_t touch_overlay(OverlayShape* out, size_t max) {
    std::lock_guard lk(g_in);
    if (!touch_has_layout() || g_gamepad || !touch_enabled() || touch_hidden()) return 0;
    size_t n = 0, k = 0;
    const TouchButton* b = touch_buttons(n);
    const uint8_t style = uint8_t(touch_style());
    // Dimmed to a third while nobody touches the screen (cutscenes, videos), back at once on the next touch.
    const bool idle = g_touches.empty() && monotonic_ns() - g_last_touch_ns > kTouchIdleNs;
    const float shade = touch_opacity_scale() * (idle ? 0.35f : 1.0f);
    const Touch* stick = nullptr;
    const Touch* camera = nullptr;
    for (const auto& t : g_touches) {
        if (t.stick == kLeftStick) stick = &t;
        if (t.stick == kRightStick) camera = &t;
    }
    for (size_t i = 0; i < n && k < max; i++) {
        bool pressed = false;
        for (const auto& t : g_touches) {
            if (t.button_index == int(i) || (t.dpad && b[i].shape == kShapeDpad && (t.button & b[i].button))) {
                pressed = true;
                break;
            }
        }
        if (!pressed)
            for (const auto& l : g_latched)
                if (l.button_index == int(i)) {
                    pressed = true;
                    break;
                }
        out[k++] = {b[i].x, b[i].y, b[i].r, std::min(1.0f, (pressed ? 0.5f : 0.2f) * shade), b[i].label,
                    style, b[i].shape, uint8_t(pressed)};
    }
    // A stick under the thumb: its ring (fixed at rest in fixed mode, where the finger went down otherwise) and the
    // knob where it is now.
    const bool stick_fixed = touch_stick_fixed();
    auto draw_stick = [&](const Touch& t, float sx, float sy, float sr, bool fixed) {
        if (k + 2 > max) return;
        const float knob_r = sr * (0.055f / 0.12f);
        float ox, oy, dx, dy;
        if (fixed) {
            ox = sx, oy = sy;
            dx = (t.x - sx * g_w) / g_h;
            dy = (t.y - sy * g_h) / g_h;
        } else {
            ox = t.x0 / g_w, oy = t.y0 / g_h;
            dx = (t.x - t.x0) / g_h;
            dy = (t.y - t.y0) / g_h;
        }
        const float len = std::hypot(dx, dy), s = len > sr ? sr / len : 1.f;
        out[k++] = {ox, oy, sr, std::min(1.0f, 0.14f * shade), 0, style, kShapeStickRing, 0};
        out[k++] = {ox + dx * s * g_h / g_w, oy + dy * s, knob_r, std::min(1.0f, 0.45f * shade), 0,
                    style, kShapeStickKnob, 0};
    };
    float sx, sy, sr;
    touch_stick_rest(sx, sy, sr);
    if (stick) {
        draw_stick(*stick, sx, sy, sr, stick_fixed);
    } else if (k < max) {  // where the stick goes
        out[k++] = {sx, sy, sr, std::min(1.0f, 0.08f * shade), 0, style, kShapeStickRing, 0};
    }
    if (camera) draw_stick(*camera, sx, sy, sr, false);
    return k;
}

void android_input_start(android_app* app) {
    std::lock_guard lk(g_in);
    init_jni(app);
    poll_pad_layout();
}

}  // namespace nx::plat
