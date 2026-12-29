// nn::swkbd::ShowKeyboard: host text prompt (P-card comment/name fields and other text entry).
// Layout (Switchbrew KeyboardConfig / ShowKeyboardArg, SDK 6-16): header UTF-16 at +0x24, sub at +0xa6,
// guide at +0x1a8, stringLenMax at +0x3ac, password at +0x3b4, isUseUtf8 at +0x3bd, initial text offset/length
// at +0x3c0/+0x3c4, work buffer pointer at +0x4d0. Output String {char* buf; size_t cap} at x0.
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <nx/cpu.h>
#include <nx/runtime.h>

#include "inline_text.h"
#include "platform.h"

namespace nx {
namespace {

std::string utf16_to_utf8(const void* ptr, size_t max_units) {
    if (!ptr || !max_units) return {};
    const auto* s = static_cast<const uint16_t*>(ptr);
    std::string out;
    for (size_t i = 0; i < max_units && s[i]; i++) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < max_units && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (s[++i] - 0xDC00);
        char b[4];
        int n;
        if (cp < 0x80) b[0] = char(cp), n = 1;
        else if (cp < 0x800) b[0] = char(0xC0 | (cp >> 6)), b[1] = char(0x80 | (cp & 63)), n = 2;
        else if (cp < 0x10000) b[0] = char(0xE0 | (cp >> 12)), b[1] = char(0x80 | ((cp >> 6) & 63)),
             b[2] = char(0x80 | (cp & 63)), n = 3;
        else b[0] = char(0xF0 | (cp >> 18)), b[1] = char(0x80 | ((cp >> 12) & 63)),
             b[2] = char(0x80 | ((cp >> 6) & 63)), b[3] = char(0x80 | (cp & 63)), n = 4;
        out.append(b, size_t(n));
    }
    return out;
}

std::vector<uint16_t> utf8_to_utf16(const std::string& s, size_t max_units) {
    std::vector<uint16_t> out;
    const auto* p = reinterpret_cast<const uint8_t*>(s.data());
    size_t i = 0;
    while (i < s.size() && out.size() < max_units) {
        uint32_t cp = p[i];
        size_t k = 1;
        if (cp >= 0xF0) k = 4, cp &= 0x07;
        else if (cp >= 0xE0) k = 3, cp &= 0x0F;
        else if (cp >= 0xC0) k = 2, cp &= 0x1F;
        if (i + k > s.size()) break;
        for (size_t j = 1; j < k; j++) {
            if ((p[i + j] & 0xC0) != 0x80) { k = 1; cp = p[i]; break; }
            cp = (cp << 6) | (p[i + j] & 0x3F);
        }
        if (cp >= 0x10000) {
            if (out.size() + 2 > max_units) break;
            cp -= 0x10000;
            out.push_back(uint16_t(0xD800 | (cp >> 10)));
            out.push_back(uint16_t(0xDC00 | (cp & 0x3FF)));
        } else {
            out.push_back(uint16_t(cp));
        }
        i += k;
    }
    return out;
}

std::string truncate_chars(const std::string& s, int max_chars) {
    if (max_chars <= 0) return s;
    int n = 0;
    size_t i = 0;
    for (; i < s.size(); i++) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if ((c & 0xC0) == 0x80) continue;
        if (n >= max_chars) break;
        n++;
    }
    return s.substr(0, i);
}

void swkbd_show(CPU& c) {
    const uint64_t out = c.x[0];
    const uint64_t arg = c.x[1];
    std::string header, sub, guide, initial;
    int max_len = 100, min_len = 0;
    bool use_utf8 = true, password = false;
    if (arg) {
        auto u32 = [&](uint64_t off) {
            uint32_t v = 0;
            std::memcpy(&v, reinterpret_cast<const void*>(arg + off), sizeof v);
            return v;
        };
        auto u8 = [&](uint64_t off) { return *reinterpret_cast<const uint8_t*>(arg + off); };
        header = utf16_to_utf8(reinterpret_cast<const void*>(arg + 0x24), 65);
        sub = utf16_to_utf8(reinterpret_cast<const void*>(arg + 0xa6), 129);
        guide = utf16_to_utf8(reinterpret_cast<const void*>(arg + 0x1a8), 257);
        int32_t mx = 0, mn = 0;
        std::memcpy(&mx, reinterpret_cast<const void*>(arg + 0x3ac), 4);
        std::memcpy(&mn, reinterpret_cast<const void*>(arg + 0x3b0), 4);
        if (mx > 0) max_len = mx;
        if (mn > 0) min_len = mn;
        uint32_t pw = 0;
        std::memcpy(&pw, reinterpret_cast<const void*>(arg + 0x3b4), 4);
        password = pw != 0;
        use_utf8 = u8(0x3bd) != 0;
        const uint32_t init_off = u32(0x3c0);
        const uint32_t init_len = u32(0x3c4);
        if (init_len > 0) {
            // P4AU's SDK is in the 6-16 range (work buffer pointer at +0x4d0); fall back to the neighbouring
            // layouts only when that slot is not a plausible pointer.
            uint64_t workbuf = 0;
            for (uint64_t off : {0x4d0ull, 0x518ull, 0x400ull}) {
                uint64_t p = 0;
                std::memcpy(&p, reinterpret_cast<const void*>(arg + off), sizeof p);
                if (p >= 0x10000) { workbuf = p; break; }
            }
            if (workbuf)
                initial = utf16_to_utf8(reinterpret_cast<const void*>(workbuf + init_off), init_len);
        }
    }
    const std::string title = header.empty() ? (sub.empty() ? std::string("P4AU") : sub) : header;
    const std::string hint = guide.empty() ? sub : guide;
    std::string text = initial;
    bool ok = true;
    if (const char* forced = std::getenv("NX_SWKBD_TEXT")) {
        text = forced;
    } else if (const char* cancel = std::getenv("NX_SWKBD_CANCEL"); cancel && *cancel == '1') {
        ok = false;
    } else {
#if defined(__linux__)
        const char* dlg = std::getenv("NX_SWKBD_DIALOG");
        const bool use_dialog = plat::headless() || (dlg && dlg[0] == '1');
        ok = use_dialog ? plat::text_input(title, hint, initial, max_len, password, text)
                        : nx::inline_text::run(title, hint, initial, max_len, password, text);
#elif defined(__ANDROID__)
        const char* dlg = std::getenv("NX_SWKBD_DIALOG");
        const bool use_dialog = dlg && dlg[0] == '1';
        ok = use_dialog ? plat::text_input(title, hint, initial, max_len, password, text)
                        : nx::inline_text::run(title, hint, initial, max_len, password, text);
#else
        ok = plat::text_input(title, hint, initial, max_len, password, text);
#endif
    }
    log("swkbd: title=\"%s\" guide=\"%s\" initial=\"%s\" max=%d min=%d utf8=%d -> %s \"%s\"",
        title.c_str(), hint.c_str(), initial.c_str(), max_len, min_len, use_utf8 ? 1 : 0,
        ok ? "OK" : "cancel", ok ? text.c_str() : "");
    if (!ok) {
        c.x[0] = 0x29F;  // cancelled (swkbd module, the same value the SDK returns)
        return;
    }
    text = truncate_chars(text, max_len);
    if (out) {
        uint64_t buf = 0, cap = 0;
        std::memcpy(&buf, reinterpret_cast<const void*>(out), 8);
        std::memcpy(&cap, reinterpret_cast<const void*>(out + 8), 8);
        if (cap > 0x100000) cap = 0x100000;  // defensive: ignore garbage padding in the String capacity field

        if (buf && cap) {
            std::vector<uint8_t> outbuf(size_t(cap), 0);
            if (use_utf8) {
                size_t n = std::min(text.size(), outbuf.size() ? outbuf.size() - 1 : size_t(0));
                if (n) std::memcpy(outbuf.data(), text.data(), n);
            } else {
                size_t max_units = outbuf.size() / 2 > 0 ? outbuf.size() / 2 - 1 : 0;
                std::vector<uint16_t> u16 = utf8_to_utf16(text, max_units);
                if (!u16.empty()) std::memcpy(outbuf.data(), u16.data(), u16.size() * 2);
            }
            std::memcpy(reinterpret_cast<void*>(buf), outbuf.data(), outbuf.size());
        }
    }
    c.x[0] = 0;
}

NX_HLE("_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", swkbd_show);

}  // namespace

namespace inline_text {
namespace {
std::mutex g_m;
std::condition_variable g_cv;
bool g_active = false, g_done = false, g_ok = false, g_password = false;
std::string g_title, g_hint, g_text;
int g_max = 0;
uint64_t g_start_ns = 0;
}  // namespace

bool active() {
    std::lock_guard lk(g_m);
    return g_active;
}

bool view(View& out) {
    std::lock_guard lk(g_m);
    if (!g_active) return false;
    out.active = true;
    out.title = g_title;
    out.hint = g_hint;
    out.text = g_text;
    out.max_len = g_max;
    out.password = g_password;
    out.now_ms = (uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count()));
    return true;
}

bool run(const std::string& title, const std::string& hint, const std::string& initial, int max_len,
         bool password, std::string& out) {
    {
        std::lock_guard lk(g_m);
        g_title = title;
        g_hint = hint;
        g_text = truncate_chars(initial, max_len);
        g_max = max_len;
        g_password = password;
        g_done = false;
        g_ok = false;
        g_active = true;
        g_start_ns = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count());
    }
#if defined(__linux__) || defined(__ANDROID__)
    if (!plat::text_overlay_platform_begin(title, hint, initial, max_len, password)) {
        std::lock_guard lk(g_m);
        g_active = false;
        return false;
    }
#endif
    std::unique_lock lk(g_m);
    g_cv.wait(lk, [] { return g_done; });
    const bool ok = g_ok;
    const std::string text = g_text;
    g_active = false;
    lk.unlock();
#if defined(__linux__) || defined(__ANDROID__)
    plat::text_overlay_platform_end();
#endif
    if (ok) out = text;
    return ok;
}

void set_text(const std::string& utf8) {
    std::lock_guard lk(g_m);
    if (!g_active || g_done) return;
    g_text = truncate_chars(utf8, g_max);
}

std::string current_text() {
    std::lock_guard lk(g_m);
    return g_active ? g_text : std::string();
}

void feed(const char* utf8) {
    if (!utf8 || !*utf8) return;
    std::lock_guard lk(g_m);
    if (!g_active || g_done) return;
    const size_t len = std::strlen(utf8);
    std::string add;
    for (size_t i = 0; i < len;) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        const size_t n = (c & 0x80) == 0 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        if (n == 1 && c < 0x20) {
            i++;
            continue;
        }
        if (i + n > len) break;
        add.append(utf8 + i, n);
        i += n;
    }
    g_text = truncate_chars(g_text + add, g_max);
}

void backspace() {
    std::lock_guard lk(g_m);
    if (!g_active || g_done || g_text.empty()) return;
    size_t i = g_text.size();
    while (i > 0 && (static_cast<unsigned char>(g_text[i - 1]) & 0xC0) == 0x80) i--;
    if (i > 0) i--;
    g_text.resize(i);
}

void submit() {
    {
        std::lock_guard lk(g_m);
        if (!g_active || g_done) return;
        g_ok = true;
        g_done = true;
    }
    g_cv.notify_all();
}

void cancel() {
    {
        std::lock_guard lk(g_m);
        if (!g_active || g_done) return;
        g_ok = false;
        g_done = true;
    }
    g_cv.notify_all();
}

}  // namespace inline_text

}  // namespace nx
