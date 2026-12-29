#include "debug_menu.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include <nx/runtime.h>

#include "custom_ost_net.h"
#include "debug_font.h"
#include "keymap.h"
#include "netplay/netplay.h"
#include "netplay/red.h"
#include "nvn/nvn_vk.h"
#include "platform.h"
#include "users.h"

namespace nx::dbg {

namespace {

constexpr int kW = 780, kH = 560;
constexpr uint32_t kBg = 0xFF0E1016;
constexpr uint32_t kCard = 0xFF171B26;
constexpr uint32_t kCardHi = 0xFF22283A;
constexpr uint32_t kBorder = 0xFF333A52;
constexpr uint32_t kText = 0xFFF2F4FA;
constexpr uint32_t kDim = 0xFF98A1BA;
constexpr uint32_t kAccent = 0xFFFFC83D;
constexpr uint32_t kGood = 0xFF5FE08A;
constexpr uint32_t kWarn = 0xFFFFB454;
constexpr uint32_t kBad = 0xFFEF6B6B;
constexpr uint32_t kInfo = 0xFF6EC8FF;
constexpr uint32_t kDark = 0xFF11131A;

enum HitId {
    kHitFps = 1, kHitFullscreen = 2, kHitCopy = 3, kHitClose = 4,
    kHitKeyboard = 5, kHitKbDefaults = 6, kHitKbBack = 7, kHitKbActionBase = 100,
};

struct Hit {
    float x, y, w, h;
    int id;
};

struct State {
    bool visible = false;
    bool dirty = true;
    std::string status;
    uint32_t status_color = kGood;
    uint64_t status_until = 0;
    uint64_t last_frame = 0;
    bool dumped = false;
    int panel = 0;    // 0 main diagnostics, 1 keyboard configuration
    int capture = -1; // int(KeyAction) waiting for a key, -1 none
    std::vector<Hit> hits;
};

State g;
SDL_Window* g_win = nullptr;
SDL_WindowID g_win_id = 0;
SDL_Renderer* g_ren = nullptr;
SDL_Texture* g_tex = nullptr;
SDL_Window* g_prev_focus = nullptr;
std::vector<uint32_t> g_px(size_t(kW) * kH);

uint64_t now_ms() { return SDL_GetTicks(); }
void show();
void hide();

// ---- drawing: CPU RGBA buffer shown through a streaming texture ------------------------------------------------

void px(int x, int y, uint32_t c) {
    if (x < 0 || y < 0 || x >= kW || y >= kH) return;
    g_px[size_t(y) * kW + x] = c;
}

void fill(int x, int y, int w, int h, uint32_t c) {
    int x0 = std::max(0, x), y0 = std::max(0, y);
    int x1 = std::min(kW, x + w), y1 = std::min(kH, y + h);
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) g_px[size_t(yy) * kW + xx] = c;
}

void frame_box(int x, int y, int w, int h, uint32_t c) {
    fill(x, y, w, 1, c);
    fill(x, y + h - 1, w, 1, c);
    fill(x, y, 1, h, c);
    fill(x + w - 1, y, 1, h, c);
}

size_t utf8_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

int text_width(const std::string& s, int scale) {
    int n = 0;
    for (size_t i = 0; i < s.size(); i += utf8_len((unsigned char)s[i])) n++;
    return n * kFontW * scale;
}

// One glyph per character: the bitmap font is ASCII only.
void text(int x, int y, const std::string& s, uint32_t c, int scale = 1) {
    int cx = x;
    for (size_t i = 0; i < s.size();) {
        unsigned char ch = (unsigned char)s[i];
        size_t len = utf8_len(ch);
        int code = (ch >= 32 && ch < 127 && len == 1) ? int(ch) : int('?');
        const uint8_t* glyph = kFont[code];
        for (int row = 0; row < kFontH; row++) {
            uint8_t bits = glyph[row];
            for (int col = 0; col < kFontW; col++)
                if (bits & (1u << col)) fill(cx + col * scale, y + row * scale, scale, scale, c);
        }
        cx += kFontW * scale;
        i += len;
    }
}

std::string fit(const std::string& s, int max_px, int scale) {
    int max_chars = max_px / (kFontW * scale);
    if (max_chars <= 0) return {};
    int n = 0;
    size_t i = 0;
    for (; i < s.size() && n < max_chars; i += utf8_len((unsigned char)s[i])) n++;
    if (i >= s.size()) return s;
    if (max_chars <= 2) return std::string(size_t(max_chars), '.');
    int keep = max_chars - 2;
    int k = 0;
    size_t cut = 0;
    for (; cut < s.size() && k < keep; cut += utf8_len((unsigned char)s[cut])) k++;
    return s.substr(0, cut) + "..";
}

void card(int x, int y, int w, int h, const std::string& title) {
    fill(x, y, w, h, kCard);
    frame_box(x, y, w, h, kBorder);
    fill(x, y, 3, h, kAccent);
    text(x + 16, y + 14, title, kAccent, 1);
}

void button(int x, int y, int w, int h, const std::string& label, int id, bool accent = false, bool enabled = true) {
    const uint32_t bg = accent ? kAccent : (enabled ? kCardHi : kCard);
    const uint32_t fg = accent ? kDark : (enabled ? kText : kDim);
    fill(x, y, w, h, bg);
    frame_box(x, y, w, h, accent ? kAccent : kBorder);
    text(x + (w - text_width(label, 1)) / 2, y + (h - kFontH) / 2, label, fg, 1);
    if (enabled) g.hits.push_back({float(x), float(y), float(w), float(h), id});
}

void pill(int x, int y, const std::string& label, uint32_t color) {
    const int w = text_width(label, 1) + 16;
    fill(x, y, w, 22, kCardHi);
    frame_box(x, y, w, 22, color);
    text(x + 8, y + 7, label, color, 1);
}

void set_status(const std::string& s, bool ok = true) {
    g.status = s;
    g.status_color = ok ? kGood : kBad;
    g.status_until = now_ms() + 4500;
    g.dirty = true;
}

// ---- panels ---------------------------------------------------------------------------------------------------

std::string slot_summary() {
    char b[64];
    std::snprintf(b, sizeof b, "Teclado J%d  /  Mando J%d", nx::keyboard_slot(), nx::gamepad_slot());
    return b;
}

std::string layout_summary() {
    switch (nx::plat::controller_layout()) {
    case 0: return "Mando Nintendo / Switch";
    case 1: return "Mando Xbox / PC";
    case 2: return "Mando PlayStation";
    default: return "Teclado";
    }
}

void draw_performance(int x, int y, int w, int h) {
    card(x, y, w, h, "RENDIMIENTO");
    const bool fps_on = nx::nvn::fps_overlay_wanted();
    pill(x + 16, y + 42, fps_on ? "ACTIVO" : "OCULTO", fps_on ? kGood : kDim);
    text(x + 16, y + 78, "Contador de FPS en pantalla", kText, 1);
    if (fps_on) {
        const uint32_t rate = nx::nvn::fps_overlay_rate();
        char b[48];
        if (rate) std::snprintf(b, sizeof b, "%u FPS (ultimo segundo)", rate);
        else std::snprintf(b, sizeof b, "Midiendo...");
        text(x + 16, y + 98, b, kGood, 1);
    } else {
        text(x + 16, y + 98, "Activalo para ver los FPS sobre el juego.", kDim, 1);
    }
    button(x + 16, y + h - 46, w - 32, 30, fps_on ? "DESACTIVAR CONTADOR DE FPS" : "ACTIVAR CONTADOR DE FPS",
           kHitFps, !fps_on);
}

nx::ost::PingSnapshot current_ping() {
    if (nx::red::active()) {
        nx::ost::PingSnapshot p;
        p.peer = true;
        const uint64_t rtt = nx::red::rtt_ns();
        if (rtt) {
            p.has_rtt = true;
            p.rtt_ms = int((rtt + 500'000ull) / 1'000'000ull);
            p.last_rtt_ns = nx::plat::monotonic_ns();
        }
        return p;
    }
    if (nx::netplay::active() && !nx::netplay::session_over()) {
        nx::ost::PingSnapshot p;
        p.peer = true;
        const uint64_t rtt = nx::netplay::rtt_ns();
        if (rtt) {
            p.has_rtt = true;
            p.rtt_ms = int((rtt + 500'000ull) / 1'000'000ull);
            p.last_rtt_ns = nx::plat::monotonic_ns();
        }
        return p;
    }
    return nx::ost::ping_snapshot();
}

void draw_ping_card(int x, int y, int w, int h) {
    card(x, y, w, h, "LATENCIA P2P");
    const nx::ost::PingSnapshot p = current_ping();
    std::string big;
    uint32_t color = kDim;
    if (!p.peer) {
        big = "SIN CONEXION";
    } else if (!p.has_rtt) {
        big = "MIDIENDO...";
        color = kInfo;
    } else {
        big = std::to_string(p.rtt_ms) + " ms";
        color = p.rtt_ms <= 70 ? kGood : (p.rtt_ms <= 150 ? kWarn : kBad);
    }
    const int big_scale = text_width(big, 3) <= w - 110 ? 3 : 2;
    text(x + 18, y + 48, big, color, big_scale);

    // Signal bars: fewer filled bars as latency grows.
    int bars = 4;
    if (p.peer && p.has_rtt) {
        if (p.rtt_ms > 180) bars = 1;
        else if (p.rtt_ms > 120) bars = 2;
        else if (p.rtt_ms > 60) bars = 3;
    } else if (!p.peer) {
        bars = 0;
    }
    for (int i = 0; i < 4; i++) {
        const int bh = 8 + i * 6;
        const int bx = x + w - 62 + i * 11;
        fill(bx, y + 86 - bh, 7, bh, i < bars ? color : kBorder);
    }

    std::string sub;
    uint32_t sub_color = kDim;
    if (!p.peer) {
        sub = "Esperando a un rival en una partida P2P.";
    } else if (!p.has_rtt) {
        sub = "Rival detectado, esperando respuesta al ping.";
    } else {
        const uint64_t age_ms =
            p.last_rtt_ns && nx::plat::monotonic_ns() > p.last_rtt_ns ? (nx::plat::monotonic_ns() - p.last_rtt_ns) / 1'000'000ull : 0;
        sub = std::string("Ida y vuelta con el otro jugador") +
              (age_ms > 1500 ? " (hace " + std::to_string(age_ms / 1000) + " s)" : "");
        if (p.rtt_ms <= 70) sub_color = kGood;
        else if (p.rtt_ms <= 150) sub_color = kWarn;
        else sub_color = kBad;
    }
    text(x + 18, y + 108, fit(sub, w - 36, 1), sub_color, 1);
    text(x + 18, y + 132, "PING/PONG interno; también en pantalla.", kDim, 1);
}

void draw_tools_card(int x, int y, int w, int h) {
    card(x, y, w, h, "HERRAMIENTAS");
    const bool fs = nx::plat::window_fullscreen();
    text(x + 16, y + 42, fs ? "Ventana: pantalla completa" : "Ventana: modo ventana", kText, 1);
    button(x + 16, y + 64, w - 32, 30, fs ? "VOLVER A VENTANA (F11)" : "PANTALLA COMPLETA (F11)", kHitFullscreen);
    button(x + 16, y + 102, w - 32, 30, "COPIAR DIAGNOSTICO", kHitCopy);
    button(x + 16, y + 140, w - 32, 30, "CONFIGURAR TECLADO", kHitKeyboard, true);
    text(x + 16, y + h - 24, "Copia FPS, ping, ranuras y ventana.", kDim, 1);
}

std::string diagnostic_text() {
    uint32_t ww = 0, wh = 0;
    nx::plat::window_size(ww, wh);
    const nx::ost::PingSnapshot p = current_ping();
    char ping[64];
    if (!p.peer) std::snprintf(ping, sizeof ping, "sin conexion P2P");
    else if (!p.has_rtt) std::snprintf(ping, sizeof ping, "midiendo");
    else std::snprintf(ping, sizeof ping, "%d ms", p.rtt_ms);
    const UserInfo u = nx::user_boot();
    std::string s;
    s += "P4AU diagnostico\n";
    s += "Usuario: " + (u.nickname.empty() ? std::string("(ninguno)") : u.nickname) + "\n";
    s += "Controles: " + slot_summary() + "\n";
    s += "Entrada detectada: " + layout_summary() + "\n";
    s += "FPS overlay: " + std::string(nx::nvn::fps_overlay_wanted() ? "activado" : "desactivado");
    if (nx::nvn::fps_overlay_wanted() && nx::nvn::fps_overlay_rate())
        s += " (" + std::to_string(nx::nvn::fps_overlay_rate()) + " fps)";
    s += "\n";
    s += std::string("Ping P2P: ") + ping + "\n";
    s += "Ventana: " + std::to_string(ww) + "x" + std::to_string(wh) +
         (nx::plat::window_fullscreen() ? " (pantalla completa)" : " (ventana)") + "\n";
    s += "Datos: " + nx::plat::data_root() + "\n";
    return s;
}

void draw_info_card(int x, int y, int w, int h) {
    card(x, y, w, h, "SESION Y CONTROLES");
    const UserInfo u = nx::user_boot();
    uint32_t ww = 0, wh = 0;
    nx::plat::window_size(ww, wh);
    text(x + 16, y + 42, fit("Usuario: " + (u.nickname.empty() ? std::string("(ninguno)") : u.nickname), w - 32, 1),
         kText, 1);
    text(x + 16, y + 62, fit("Ranuras: " + slot_summary(), w - 32, 1), kText, 1);
    text(x + 16, y + 82, fit("Entrada: " + layout_summary(), w - 32, 1), kText, 1);
    const std::string win = ww && wh ? "Ventana: " + std::to_string(ww) + " x " + std::to_string(wh)
                                     : std::string("Ventana: sin ventana (headless)");
    text(x + 16, y + 102, fit(win, w - 32, 1), kDim, 1);
    text(x + 16, y + 128, "Mapas PC: keymap.txt / gamepad.txt.", kDim, 1);
    text(x + 16, y + 148, "Ranura del mando: controls.txt.", kDim, 1);
}

std::string key_action_keys_text(KeyAction a) {
    auto keys = keymap_keys(a);
    std::string s;
    for (uint32_t sc : keys) {
        if (!s.empty()) s += " / ";
        s += key_scancode_display(sc);
    }
    return s.empty() ? "(sin asignar)" : s;
}

void draw_keyboard_panel() {
    constexpr int colW = 354, rowH = 38, y0 = 78;
    for (int i = 0; i < int(kKeyActionCount); i++) {
        const KeyAction a = KeyAction(i);
        const int col = i / 10, row = i % 10;
        const int x = 24 + col * (colW + 24);
        const int y = y0 + row * rowH;
        const bool cap = g.capture == i;
        fill(x, y, colW, rowH - 4, cap ? kCardHi : kCard);
        frame_box(x, y, colW, rowH - 4, cap ? kAccent : kBorder);
        text(x + 10, y + 11, key_action_display(a), cap ? kAccent : kText, 1);
        const std::string val = cap ? std::string("Pulsa tecla... (ESC)") : key_action_keys_text(a);
        text(x + 138, y + 11, fit(val, 108, 1), cap ? kAccent : kDim, 1);
        button(x + colW - 100, y + 4, 92, rowH - 12, cap ? "CANCELAR" : "CAMBIAR",
               kHitKbActionBase + i, cap);
    }
}

void build_frame() {
    g.hits.clear();
    fill(0, 0, kW, kH, kBg);
    fill(24, 20, 4, 34, kAccent);
    text(40, 20, g.panel == 1 ? "P4AU  /  TECLADO" : "P4AU  /  DIAGNOSTICO", kAccent, 2);
    text(40, 44, g.panel == 1 ? "Mapa de teclado del jugador (keymap.txt)" : "Panel de pruebas y estado de la sesion",
         kDim, 1);
    pill(kW - 100, 24, "F1", kAccent);

    if (g.panel == 1) {
        draw_keyboard_panel();
        fill(0, kH - 58, kW, 58, kCard);
        fill(0, kH - 58, kW, 1, kBorder);
        if (!g.status.empty() && now_ms() < g.status_until)
            text(24, kH - 38, g.status, g.status_color, 1);
        else
            text(24, kH - 38, "Clic en CAMBIAR y pulsa la nueva tecla. ESC cancela.", kDim, 1);
        button(24, kH - 86, 210, 28, "RESTAURAR POR DEFECTO", kHitKbDefaults);
        button(244, kH - 86, 120, 28, "VOLVER", kHitKbBack);
        button(kW - 124, kH - 46, 100, 28, "CERRAR", kHitClose);
        return;
    }

    draw_performance(24, 78, 354, 166);
    draw_ping_card(402, 78, 354, 166);
    draw_info_card(24, 260, 354, 210);
    draw_tools_card(402, 260, 354, 210);

    fill(0, kH - 58, kW, 58, kCard);
    fill(0, kH - 58, kW, 1, kBorder);
    if (!g.status.empty() && now_ms() < g.status_until)
        text(24, kH - 38, g.status, g.status_color, 1);
    else
        text(24, kH - 38, "Clic en las opciones del panel. F1 cierra.", kDim, 1);
    button(kW - 124, kH - 46, 100, 28, "CERRAR", kHitClose);
}

void dump_ppm(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", kW, kH);
    for (uint32_t c : g_px) {
        uint8_t rgb[3] = {uint8_t((c >> 16) & 0xFF), uint8_t((c >> 8) & 0xFF), uint8_t(c & 0xFF)};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

void present() {
    build_frame();
    if (g_ren && g_tex) {
        SDL_UpdateTexture(g_tex, nullptr, g_px.data(), kW * 4);
        SDL_RenderClear(g_ren);
        SDL_RenderTexture(g_ren, g_tex, nullptr, nullptr);
        SDL_RenderPresent(g_ren);
    }
}

// ---- actions --------------------------------------------------------------------------------------------------

void activate(int id) {
    if (id == kHitClose) {
        hide();
        return;
    }
    if (id == kHitKeyboard) {
        g.panel = 1;
        g.capture = -1;
        g.dirty = true;
        return;
    }
    if (id == kHitKbBack) {
        g.panel = 0;
        g.capture = -1;
        g.dirty = true;
        return;
    }
    if (id == kHitKbDefaults) {
        keymap_reset_defaults();
        controls_save(nx::plat::data_root());
        g.capture = -1;
        set_status("Mapa de teclado por defecto restaurado", true);
        return;
    }
    if (id >= kHitKbActionBase && id < kHitKbActionBase + int(kKeyActionCount)) {
        g.capture = id - kHitKbActionBase;
        set_status(std::string("Pulsa una tecla para ") + key_action_display(KeyAction(g.capture)) + " (ESC cancela)",
                   true);
        g.dirty = true;
        return;
    }
    if (id == kHitFps) {
        bool on = !nx::nvn::fps_overlay_wanted();
        nx::nvn::set_fps_overlay(on);
        nx::nvn::present_pass_refresh();  // the overlay needs the present pass: remake the swapchain
        set_status(on ? "Contador de FPS activado" : "Contador de FPS desactivado", true);
        return;
    }
    if (id == kHitFullscreen) {
        nx::plat::toggle_fullscreen();
        set_status(nx::plat::window_fullscreen() ? "Pantalla completa activada" : "Modo ventana activado", true);
        return;
    }
    if (id == kHitCopy) {
        const std::string s = diagnostic_text();
        if (SDL_SetClipboardText(s.c_str())) set_status("Diagnostico copiado al portapapeles", true);
        else set_status("No se pudo copiar el diagnostico", false);
        return;
    }
}

void click(float mx, float my) {
    for (auto it = g.hits.rbegin(); it != g.hits.rend(); ++it) {
        if (mx >= it->x && mx < it->x + it->w && my >= it->y && my < it->y + it->h) {
            activate(it->id);
            return;
        }
    }
}

void key_down(uint32_t scancode) {
    if (g.capture >= 0) {
        if (scancode == SDL_SCANCODE_ESCAPE) {
            g.capture = -1;
            set_status("Cambio cancelado", true);
            return;
        }
        if (scancode == 0) return;
        const KeyAction a = KeyAction(g.capture);
        keymap_assign(a, scancode);
        controls_save(nx::plat::data_root());
        const std::string msg = std::string(key_action_display(a)) + " = " + key_scancode_display(scancode);
        g.capture = -1;
        set_status(msg, true);
        return;
    }
    if (scancode == SDL_SCANCODE_F1) {
        hide();
        return;
    }
    if (scancode == SDL_SCANCODE_ESCAPE) {
        if (g.panel == 1) {
            g.panel = 0;
            g.capture = -1;
            g.dirty = true;
        } else {
            hide();
        }
        return;
    }
    if (g.panel == 0 && scancode == SDL_SCANCODE_F11) {
        activate(kHitFullscreen);
    } else if (g.panel == 0 && scancode == SDL_SCANCODE_F2) {
        activate(kHitFps);
    }
}

void show() {
    if (g.visible) return;
    g.visible = true;
    g.dirty = true;
    g.last_frame = 0;
    g.dumped = false;
    g.panel = 0;
    g.capture = -1;
    g.status.clear();

    if (!nx::plat::headless()) {
        if (!g_win) {
            g_win = SDL_CreateWindow("P4AU - Diagnostico (F1)", kW, kH,
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
            if (!g_win) {
                nx::log("debug_menu: SDL_CreateWindow: %s", SDL_GetError());
                g.visible = false;
                return;
            }
            g_win_id = SDL_GetWindowID(g_win);
            SDL_Rect usable{};
            if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable))
                SDL_SetWindowPosition(g_win, usable.x + (usable.w - kW) / 2, usable.y + (usable.h - kH) / 2);
            g_ren = SDL_CreateRenderer(g_win, nullptr);
            if (!g_ren) {
                nx::log("debug_menu: SDL_CreateRenderer: %s", SDL_GetError());
                SDL_DestroyWindow(g_win);
                g_win = nullptr;
                g.visible = false;
                return;
            }
            SDL_SetRenderVSync(g_ren, 0);
            g_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kW, kH);
            if (!g_tex) {
                nx::log("debug_menu: SDL_CreateTexture: %s", SDL_GetError());
                SDL_DestroyRenderer(g_ren);
                SDL_DestroyWindow(g_win);
                g_ren = nullptr;
                g_win = nullptr;
                g.visible = false;
                return;
            }
            SDL_SetTextureScaleMode(g_tex, SDL_SCALEMODE_NEAREST);
        }
        SDL_ShowWindow(g_win);
        g_prev_focus = SDL_GetKeyboardFocus();
        SDL_RaiseWindow(g_win);
    }
    nx::log("debug_menu: open (%s)", nx::plat::headless() ? "headless" : "window");
}

void hide() {
    if (!g.visible) return;
    g.visible = false;
    if (g_prev_focus) {
        SDL_RaiseWindow(g_prev_focus);
        g_prev_focus = nullptr;
    }
    if (g_win) SDL_HideWindow(g_win);
    nx::log("debug_menu: close");
}

}  // namespace

bool menu_visible() { return g.visible; }

void menu_toggle() {
    if (g.visible) hide(); else show();
}

bool menu_event(const SDL_Event& e) {
    if (!g.visible) return false;
    switch (e.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (g_win && e.window.windowID == g_win_id) {
            hide();
            return true;
        }
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        if (g_win && e.window.windowID == g_win_id) g.dirty = true;
        return false;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (g_win && e.button.windowID == g_win_id) {
            if (e.button.button == SDL_BUTTON_LEFT) click(e.button.x, e.button.y);
            return true;
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (g_win && e.key.windowID == g_win_id) {
            if (!e.key.repeat) key_down(e.key.scancode);
            return true;
        }
        break;
    default:
        break;
    }
    return false;
}

void menu_poll() {
    static bool auto_tried = false;
    if (!auto_tried) {
        auto_tried = true;
        if (std::getenv("NX_DEBUG_MENU_AUTO")) show();
    }
    if (!g.visible) return;

    uint64_t t = now_ms();
    if (const char* dir = std::getenv("NX_DEBUG_MENU_DUMP"); dir && !g.dumped) {
        g.dumped = true;
        build_frame();
        dump_ppm(std::string(dir) + "/menu_diag.ppm");
        g.dirty = true;
    }

    if (g.dirty || (g_ren && t - g.last_frame >= 200)) {
        present();
        g.last_frame = t;
        g.dirty = false;
    }
}

}  // namespace nx::dbg

#else  // no debug menu on the other hosts yet

namespace nx::dbg {

bool menu_visible() { return false; }
void menu_toggle() {}
void menu_poll() {}
bool menu_event(const void*) { return false; }

}  // namespace nx::dbg

#endif
