#if defined(_WIN32)
#include "win_menu.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <nx/runtime.h>

#include "custom_ost_net.h"
#include "keymap.h"
#include "netplay/netplay.h"
#include "netplay/red.h"
#include "nvn/nvn_vk.h"
#include "platform.h"
#include "users.h"

namespace nx::winmenu {

namespace {

constexpr int kW = 780, kH = 560;
const COLORREF kBg = RGB(14, 16, 22), kCard = RGB(23, 27, 38), kCardHi = RGB(34, 40, 58),
               kBorder = RGB(51, 58, 82), kText = RGB(242, 244, 250), kDim = RGB(152, 161, 186),
               kAccent = RGB(255, 200, 61), kGood = RGB(95, 224, 138), kWarn = RGB(255, 180, 84),
               kBad = RGB(239, 107, 107), kInfo = RGB(110, 200, 255), kDark = RGB(17, 19, 26);

enum { kHitFps = 1, kHitFullscreen = 2, kHitCopy = 3, kHitClose = 4 };

struct Hit {
    RECT r;
    int id;
};

HWND g_menu = nullptr;
HWND g_game = nullptr;
HFONT g_font = nullptr, g_font_b = nullptr, g_font_s = nullptr;
std::vector<Hit> g_hits;
std::atomic<bool> g_visible{false};
std::string g_status;
uint64_t g_status_until = 0;

uint64_t now_ms() { return uint64_t(GetTickCount64()); }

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

std::wstring ws(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring(s.begin(), s.end());
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

void fill_rect(HDC dc, int x, int y, int w, int h, COLORREF c) {
    RECT r{x, y, x + w, y + h};
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

void box(HDC dc, int x, int y, int w, int h, COLORREF c) {
    RECT r{x, y, x + w, y + h};
    HBRUSH old = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HPEN op = (HPEN)SelectObject(dc, p);
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, op);
    DeleteObject(p);
    SelectObject(dc, old);
}

int text_width(HDC dc, const std::string& s, HFONT font) {
    HFONT old = (HFONT)SelectObject(dc, font ? font : g_font);
    SIZE sz{};
    GetTextExtentPoint32W(dc, ws(s).c_str(), int(ws(s).size()), &sz);
    SelectObject(dc, old);
    return int(sz.cx);
}

void draw_text(HDC dc, int x, int y, int w, int h, const std::string& s, COLORREF c, HFONT font,
               UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
    RECT r{x, y, x + w, y + h};
    HFONT old = (HFONT)SelectObject(dc, font ? font : g_font);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, ws(s).c_str(), -1, &r, flags);
    SelectObject(dc, old);
}

void add_hit(int x, int y, int w, int h, int id) { g_hits.push_back({RECT{x, y, x + w, y + h}, id}); }

void card(HDC dc, int x, int y, int w, int h, const std::string& title) {
    fill_rect(dc, x, y, w, h, kCard);
    box(dc, x, y, w, h, kBorder);
    fill_rect(dc, x, y, 4, h, kAccent);
    draw_text(dc, x + 16, y + 14, w - 32, 20, title, kAccent, g_font_s);
}

void button(HDC dc, int x, int y, int w, int h, const std::string& label, int id, bool accent = false) {
    fill_rect(dc, x, y, w, h, accent ? kAccent : kCardHi);
    box(dc, x, y, w, h, accent ? kAccent : kBorder);
    draw_text(dc, x, y, w, h, label, accent ? kDark : kText, g_font_s,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    add_hit(x, y, w, h, id);
}

void pill(HDC dc, int x, int y, const std::string& label, COLORREF color) {
    const int w = text_width(dc, label, g_font_s) + 18;
    fill_rect(dc, x, y, w, 24, kCardHi);
    box(dc, x, y, w, 24, color);
    draw_text(dc, x + 8, y, w - 16, 24, label, color, g_font_s);
}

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

void paint(HDC dc) {
    g_hits.clear();
    fill_rect(dc, 0, 0, kW, kH, kBg);
    fill_rect(dc, 24, 20, 4, 34, kAccent);
    draw_text(dc, 40, 18, 600, 32, "P4AU  /  DIAGNOSTICO", kAccent, g_font_b);
    draw_text(dc, 40, 46, 600, 20, "Panel de pruebas y estado de la sesion", kDim, g_font_s);
    pill(dc, kW - 100, 24, "F1", kAccent);

    // Rendimiento
    card(dc, 24, 78, 354, 166, "RENDIMIENTO");
    const bool fps_on = nx::nvn::fps_overlay_wanted();
    pill(dc, 40, 120, fps_on ? "ACTIVO" : "OCULTO", fps_on ? kGood : kDim);
    draw_text(dc, 40, 156, 322, 20, "Contador de FPS en pantalla", kText, g_font_s);
    if (fps_on) {
        const uint32_t rate = nx::nvn::fps_overlay_rate();
        char b[64];
        if (rate) std::snprintf(b, sizeof b, "%u FPS (ultimo segundo)", rate);
        else std::snprintf(b, sizeof b, "Midiendo...");
        draw_text(dc, 40, 176, 322, 20, b, kGood, g_font_s);
    } else {
        draw_text(dc, 40, 176, 322, 20, "Activalo para ver los FPS sobre el juego.", kDim, g_font_s);
    }
    button(dc, 40, 198, 322, 30, fps_on ? "DESACTIVAR CONTADOR DE FPS" : "ACTIVAR CONTADOR DE FPS", kHitFps, !fps_on);

    // Latencia P2P
    card(dc, 402, 78, 354, 166, "LATENCIA P2P");
    const nx::ost::PingSnapshot p = current_ping();
    std::string big;
    COLORREF color = kDim;
    if (!p.peer) big = "SIN CONEXION";
    else if (!p.has_rtt) big = "MIDIENDO...", color = kInfo;
    else {
        big = std::to_string(p.rtt_ms) + " ms";
        color = p.rtt_ms <= 70 ? kGood : (p.rtt_ms <= 150 ? kWarn : kBad);
    }
    draw_text(dc, 420, 116, 320, 42, big, color, g_font_b);
    int bars = 4;
    if (p.peer && p.has_rtt) bars = p.rtt_ms > 180 ? 1 : (p.rtt_ms > 120 ? 2 : (p.rtt_ms > 60 ? 3 : 4));
    else if (!p.peer) bars = 0;
    for (int i = 0; i < 4; i++) {
        int bh = 8 + i * 6;
        fill_rect(dc, 694 + i * 11, 168 - bh, 7, bh, i < bars ? color : kBorder);
    }
    std::string sub;
    COLORREF sub_color = kDim;
    if (!p.peer) sub = "Esperando a un rival en una partida P2P.";
    else if (!p.has_rtt) sub = "Rival detectado, esperando respuesta al ping.";
    else {
        const uint64_t age_ms = p.last_rtt_ns && nx::plat::monotonic_ns() > p.last_rtt_ns
                                    ? (nx::plat::monotonic_ns() - p.last_rtt_ns) / 1'000'000ull
                                    : 0;
        sub = "Ida y vuelta con el otro jugador" +
              (age_ms > 1500 ? " (hace " + std::to_string(age_ms / 1000) + " s)" : "");
        sub_color = p.rtt_ms <= 70 ? kGood : (p.rtt_ms <= 150 ? kWarn : kBad);
    }
    draw_text(dc, 420, 180, 320, 20, sub, sub_color, g_font_s);
    draw_text(dc, 420, 208, 320, 20, "PING/PONG interno; tambien en pantalla.", kDim, g_font_s);

    // Sesion y controles
    card(dc, 24, 260, 354, 210, "SESION Y CONTROLES");
    const UserInfo u = nx::user_boot();
    uint32_t ww = 0, wh = 0;
    nx::plat::window_size(ww, wh);
    draw_text(dc, 40, 296, 322, 20, "Usuario: " + (u.nickname.empty() ? std::string("(ninguno)") : u.nickname), kText,
              g_font_s);
    draw_text(dc, 40, 318, 322, 20, "Ranuras: " + slot_summary(), kText, g_font_s);
    draw_text(dc, 40, 340, 322, 20, "Entrada: " + layout_summary(), kText, g_font_s);
    draw_text(dc, 40, 362, 322, 20, "Ventana: " + std::to_string(ww) + " x " + std::to_string(wh), kDim, g_font_s);
    draw_text(dc, 40, 396, 322, 20, "Mapas PC: keymap.txt / gamepad.txt.", kDim, g_font_s);
    draw_text(dc, 40, 420, 322, 20, "Ranura del mando: controls.txt.", kDim, g_font_s);

    // Herramientas
    card(dc, 402, 260, 354, 210, "HERRAMIENTAS");
    const bool fs = nx::plat::window_fullscreen();
    draw_text(dc, 420, 296, 320, 20, fs ? "Ventana: pantalla completa" : "Ventana: modo ventana", kText, g_font_s);
    button(dc, 420, 320, 318, 30, fs ? "VOLVER A VENTANA (F11)" : "PANTALLA COMPLETA (F11)", kHitFullscreen);
    button(dc, 420, 360, 318, 30, "COPIAR DIAGNOSTICO", kHitCopy);
    draw_text(dc, 420, 432, 320, 20, "Copia FPS, ping, ranuras y ventana.", kDim, g_font_s);

    // Footer
    fill_rect(dc, 0, kH - 58, kW, 58, kCard);
    fill_rect(dc, 0, kH - 58, kW, 1, kBorder);
    if (!g_status.empty() && now_ms() < g_status_until)
        draw_text(dc, 24, kH - 46, 620, 28, g_status, kGood, g_font_s);
    else
        draw_text(dc, 24, kH - 46, 620, 28, "Clic en las opciones del panel. F1 cierra.", kDim, g_font_s);
    button(dc, kW - 124, kH - 46, 100, 28, "CERRAR", kHitClose);
}

void set_status(const std::string& s) {
    g_status = s;
    g_status_until = now_ms() + 4500;
    if (g_menu) InvalidateRect(g_menu, nullptr, FALSE);
}

void refresh() {
    if (g_menu) InvalidateRect(g_menu, nullptr, FALSE);
}

void copy_to_clipboard(const std::string& text) {
    const std::wstring w = ws(text);
    if (!OpenClipboard(g_menu)) return;
    EmptyClipboard();
    const SIZE_T bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        void* dst = GlobalLock(mem);
        if (dst) {
            std::memcpy(dst, w.c_str(), bytes);
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
            else mem = nullptr;
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

void hide_menu() {
    if (!g_visible.exchange(false)) return;
    if (g_menu) ShowWindow(g_menu, SW_HIDE);
    if (g_game) SetForegroundWindow(g_game);
    nx::log("win_menu: close");
}

void activate(int id) {
    if (id == kHitClose) {
        hide_menu();
        return;
    }
    if (id == kHitFps) {
        const bool on = !nx::nvn::fps_overlay_wanted();
        nx::nvn::set_fps_overlay(on);
        nx::nvn::present_pass_refresh();
        set_status(on ? "Contador de FPS activado" : "Contador de FPS desactivado");
        return;
    }
    if (id == kHitFullscreen) {
        nx::plat::toggle_fullscreen();
        set_status(nx::plat::window_fullscreen() ? "Pantalla completa activada" : "Modo ventana activado");
        return;
    }
    if (id == kHitCopy) {
        copy_to_clipboard(diagnostic_text());
        set_status("Diagnostico copiado al portapapeles");
    }
}

LRESULT CALLBACK menu_wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_CREATE: {
        HDC dc = GetDC(h);
        int dpi = GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(h, dc);
        auto make_font = [&](int px, int weight) {
            return CreateFontW(-MulDiv(px, dpi, 96), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        };
        g_font = make_font(15, FW_NORMAL);
        g_font_b = make_font(20, FW_BOLD);
        g_font_s = make_font(12, FW_NORMAL);
        SetTimer(h, 1, 250, nullptr);
        return 0;
    }
    case WM_TIMER:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        if (g_font) DeleteObject(g_font), g_font = nullptr;
        if (g_font_b) DeleteObject(g_font_b), g_font_b = nullptr;
        if (g_font_s) DeleteObject(g_font_s), g_font_s = nullptr;
        g_menu = nullptr;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, kW, kH);
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        paint(mem);
        BitBlt(dc, 0, 0, kW, kH, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = int(short(LOWORD(l))), y = int(short(HIWORD(l)));
        for (auto it = g_hits.rbegin(); it != g_hits.rend(); ++it) {
            if (x >= it->r.left && x < it->r.right && y >= it->r.top && y < it->r.bottom) {
                activate(it->id);
                return 0;
            }
        }
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        if (w == VK_F1 || w == VK_ESCAPE) {
            if (!(l & 0x40000000)) hide_menu();
            return 0;
        }
        if (l & 0x40000000) return 0;
        if (w == VK_F11) activate(kHitFullscreen);
        else if (w == VK_F2) activate(kHitFps);
        return 0;
    }
    case WM_CLOSE:
        hide_menu();
        return 0;
    default:
        return DefWindowProcW(h, msg, w, l);
    }
}

void create_menu_window() {
    if (g_menu) return;
    static bool registered = false;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    if (!registered) {
        registered = true;
        WNDCLASSW wc{};
        wc.lpfnWndProc = menu_wndproc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"P4AUConfigMenuWin";
        RegisterClassW(&wc);
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT r{0, 0, kW, kH};
    AdjustWindowRect(&r, style, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    g_menu = CreateWindowExW(0, L"P4AUConfigMenuWin", L"P4AU - Diagnostico (F1)", style, std::max(0, x),
                             std::max(0, y), w, h, nullptr, nullptr, hi, nullptr);
    if (!g_menu) nx::log("win_menu: CreateWindow failed (%lu)", GetLastError());
}

}  // namespace

void init() { nx::log("win_menu: diagnostics panel ready"); }

void toggle(void* game_hwnd) {
    if (game_hwnd) g_game = static_cast<HWND>(game_hwnd);
    if (g_visible.load()) {
        hide_menu();
        return;
    }
    create_menu_window();
    if (!g_menu) return;
    g_visible = true;
    g_status.clear();
    ShowWindow(g_menu, SW_SHOW);
    SetForegroundWindow(g_menu);
    SetFocus(g_menu);
    InvalidateRect(g_menu, nullptr, FALSE);
    nx::log("win_menu: open");
}

void close() { hide_menu(); }

bool visible() { return g_visible.load(); }

}  // namespace nx::winmenu
#endif  // _WIN32
