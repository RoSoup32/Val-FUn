/*
 *  Valorant DMA ESP — 2nd-PC program  (READ-ONLY)
 *  ==============================================
 *  Reads game memory via FPGA DMA (vmm.dll / leechcore.dll / FTD3XX.dll).
 *  Draws the ESP on a pure-black fullscreen window.
 *  The hardware fuser chroma-keys the black out to overlay onto the main monitor.
 *
 *  Controls:
 *      F1      — open ESP window  (start drawing)
 *      F2      — close ESP window (stop drawing)
 *      INSERT  — settings menu (click-through when closed)
 *      F3      — exit the program
 */

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#include <iostream>
#include <thread>
#include <atomic>
#include <vector>
#include <string>
#include <map>
#include <mutex>
#include <cstdio>
#include <algorithm>

#include "DMA/DMA.h"
#include "Offsets/Offsets.h"
#include "Offsets/OffsetLoader.h"
#include "Math/Math.h"
#include "PlayerLoop/PlayerLoop.h"
#include "Config.h"
#include "Menu.h"

// ---- globals ---------------------------------------------------------------

std::atomic<bool> g_esp_active{false};
static std::atomic<bool> g_running{true};
static std::atomic<bool> g_want_esp{false};   // main thread sets, render thread acts
static HWND g_esp_hwnd = nullptr;

/* BoxData / g_boxes_front / g_boxes_back / g_boxes_dirty from PlayerLoop.h */

// ---- GDI helpers -----------------------------------------------------------

static HPEN GetPen(COLORREF c, int w)
{
    static std::map<unsigned long long, HPEN> cache;
    unsigned long long key = ((unsigned long long)c << 8) | (unsigned)w;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    HPEN p = CreatePen(PS_SOLID, w, c);
    cache[key] = p;
    return p;
}

static void Line(HDC dc, float x1, float y1, float x2, float y2, COLORREF c, int w)
{
    HPEN old = (HPEN)SelectObject(dc, GetPen(c, w));
    MoveToEx(dc, (int)x1, (int)y1, nullptr);
    LineTo(dc, (int)x2, (int)y2);
    SelectObject(dc, old);
}

static void RectOutline(HDC dc, float x, float y, float w, float h, COLORREF c, int t)
{
    HPEN oldP = (HPEN)SelectObject(dc, GetPen(c, t));
    HBRUSH oldB = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, (int)x, (int)y, (int)(x + w), (int)(y + h));
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
}

static void CornerBox(HDC dc, float x, float y, float w, float h, COLORREF c, int t)
{
    float l = std::min(w, h) * 0.28f;
    if (l < 3.f) l = 3.f;
    Line(dc, x, y, x + l, y, c, t);                 Line(dc, x, y, x, y + l, c, t);
    Line(dc, x + w, y, x + w - l, y, c, t);         Line(dc, x + w, y, x + w, y + l, c, t);
    Line(dc, x, y + h, x + l, y + h, c, t);         Line(dc, x, y + h, x, y + h - l, c, t);
    Line(dc, x + w, y + h, x + w - l, y + h, c, t); Line(dc, x + w, y + h, x + w, y + h - l, c, t);
}

static void DrawEsp(HDC dc, const RECT& rc)
{
    const Config cfg = g_cfg;               // consistent snapshot for this frame
    const float cx = rc.right * 0.5f, cy = rc.bottom * 0.5f;

    SelectObject(dc, Menu::Font());
    SetBkMode(dc, TRANSPARENT);

    static HBRUSH barBg = CreateSolidBrush(RGB(20, 20, 20));

    for (auto& b : g_boxes_front)
    {
        float hp = b.health / 100.f;
        if (hp > 1.f) hp = 1.f;
        if (hp < 0.f) hp = 0.f;

        const bool vis = cfg.visCheck && !b.ally && b.visible;
        const COLORREF col = PaletteColor(b.ally ? cfg.allyColor : (vis ? cfg.visColor : cfg.enemyColor));
        const int bt = (int)cfg.boxThick, st = (int)cfg.skelThick;

        if (cfg.boxFill) {
            /* hatch gaps are painted in the key colour (pure black) so the fuser makes them see-through;
               a TRANSPARENT bk mode is not honoured by FillRect and left the gaps white */
            HBRUSH hatch = CreateHatchBrush(HS_BDIAGONAL, col);
            RECT fr = { (int)b.x, (int)b.y, (int)(b.x + b.w), (int)(b.y + b.h) };
            const int  oldMode  = SetBkMode(dc, OPAQUE);
            const COLORREF oldBk = SetBkColor(dc, RGB(0, 0, 0));
            FillRect(dc, &fr, hatch);
            SetBkColor(dc, oldBk);
            SetBkMode(dc, oldMode);
            DeleteObject(hatch);
        }

        if (cfg.box) {
            if (cfg.boxStyle == 0) RectOutline(dc, b.x, b.y, b.w, b.h, col, bt);
            else                   CornerBox(dc, b.x, b.y, b.w, b.h, col, bt);
        }

        if (cfg.skeleton && b.has_skeleton) {
            const COLORREF sc = PaletteColor(vis ? cfg.visColor : cfg.skelColor);
            for (auto& l : b.bones) Line(dc, l.x1, l.y1, l.x2, l.y2, sc, st);
        }

        if (cfg.headDot && b.has_head) {
            float r = std::max(2.f, b.h * 0.035f);
            HPEN oldP = (HPEN)SelectObject(dc, GetPen(PaletteColor(cfg.headColor), 2));
            HBRUSH oldB = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
            Ellipse(dc, (int)(b.hx - r), (int)(b.hy - r), (int)(b.hx + r), (int)(b.hy + r));
            SelectObject(dc, oldB);
            SelectObject(dc, oldP);
        }

        if (cfg.snaplines) {
            float oy = cfg.snapOrigin == 0 ? (float)rc.bottom : (cfg.snapOrigin == 1 ? cy : 0.f);
            float ty = cfg.snapOrigin == 2 ? b.y : b.y + b.h;
            Line(dc, cx, oy, b.x + b.w * 0.5f, ty, col, 1);
        }

        if (cfg.healthBar) {
            float barX = b.x - 6.f, barTop = b.y, barBot = b.y + b.h;
            float fillTop = barBot - b.h * hp;
            RECT barRect = { (int)(barX - 1), (int)(barTop - 1), (int)(barX + 4), (int)(barBot + 1) };
            FillRect(dc, &barRect, barBg);
            HBRUSH barFill = CreateSolidBrush(RGB((int)(255 * (1.f - hp)), (int)(255 * hp), 0));
            RECT fillRect = { (int)barX, (int)fillTop, (int)(barX + 3), (int)barBot };
            FillRect(dc, &fillRect, barFill);
            DeleteObject(barFill);

            if (cfg.healthText) {
                char hb[8]; snprintf(hb, sizeof(hb), "%d", (int)b.health);
                float ty = fillTop - 7.f;
                if (ty < barTop - 4.f) ty = barTop - 4.f;
                Menu::Txt(dc, (int)barX - 30, (int)ty, 24, hb, RGB(255, 255, 255), DT_RIGHT);
            }
        }

        if (cfg.distance) {
            char db[16]; snprintf(db, sizeof(db), "%dm", (int)b.dist);
            Menu::Txt(dc, (int)b.x - 20, (int)(b.y + b.h + 2), (int)b.w + 40, db, RGB(255, 255, 255), DT_CENTER);
        }
    }

    if (cfg.crosshair) {
        HPEN old = (HPEN)SelectObject(dc, GetPen(RGB(255, 255, 255), 1));
        MoveToEx(dc, (int)cx - 8, (int)cy, nullptr); LineTo(dc, (int)cx + 9, (int)cy);
        MoveToEx(dc, (int)cx, (int)cy - 8, nullptr); LineTo(dc, (int)cx, (int)cy + 9);
        SelectObject(dc, old);
    }

    if (cfg.enemyCount) {
        char eb[32]; snprintf(eb, sizeof(eb), "ENEMIES  %d", g_enemy_count.load());
        Menu::Txt(dc, (int)cx - 100, 14, 200, eb, RGB(255, 255, 255), DT_CENTER);
    }

    if (cfg.showStats) {
        static DWORD t0 = GetTickCount(); static int frames = 0, fps = 0;
        ++frames;
        DWORD now = GetTickCount();
        if (now - t0 >= 1000) { fps = frames; frames = 0; t0 = now; }
        char sb[64]; snprintf(sb, sizeof(sb), "FPS %d   DMA %d Hz   shown %d", fps, g_loop_hz.load(), (int)g_boxes_front.size());
        Menu::Txt(dc, 12, 10, 360, sb, RGB(255, 255, 255));
    }
}

// ---- GDI ESP window --------------------------------------------------------

static LRESULT CALLBACK EspWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_MOUSEMOVE:     Menu::OnMove(lp); return 0;
    case WM_LBUTTONDOWN:   SetCapture(hwnd); Menu::OnLDown(lp); return 0;
    case WM_LBUTTONUP:     ReleaseCapture(); Menu::OnLUp(lp); return 0;
    case WM_RBUTTONDOWN:   Menu::OnRDown(lp); return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        RECT rc;
        GetClientRect(hwnd, &rc);

        /* persistent backbuffer — allocated once, reused every frame */
        static HDC     s_memDC  = nullptr;
        static HBITMAP s_memBmp = nullptr;
        static HBITMAP s_oldBmp = nullptr;
        static int     s_bw = 0, s_bh = 0;

        if (!s_memDC || rc.right != s_bw || rc.bottom != s_bh) {
            if (s_memDC) {
                SelectObject(s_memDC, s_oldBmp);
                DeleteObject(s_memBmp);
                DeleteDC(s_memDC);
            }
            s_memDC  = CreateCompatibleDC(hdc);
            s_memBmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
            s_oldBmp = (HBITMAP)SelectObject(s_memDC, s_memBmp);
            s_bw = rc.right;
            s_bh = rc.bottom;
        }

        static HBRUSH bgBrush = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(s_memDC, &rc, bgBrush);

        {
            std::lock_guard<std::mutex> lk(g_boxes_mtx);
            if (g_boxes_dirty.exchange(false))
                std::swap(g_boxes_front, g_boxes_back);
        }

        DrawEsp(s_memDC, rc);
        Menu::Draw(s_memDC);

        BitBlt(hdc, 0, 0, rc.right, rc.bottom, s_memDC, 0, 0, SRCCOPY);

        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1; /* we handle our own background */
    case WM_DESTROY:
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

/* menu closed -> the overlay is click-through; menu open -> it takes the mouse */
static void ApplyClickThrough(bool menuOpen)
{
    if (!g_esp_hwnd) return;
    LONG_PTR ex = GetWindowLongPtrA(g_esp_hwnd, GWL_EXSTYLE);
    if (menuOpen) ex &= ~(LONG_PTR)WS_EX_TRANSPARENT;
    else          ex |= WS_EX_TRANSPARENT;
    SetWindowLongPtrA(g_esp_hwnd, GWL_EXSTYLE, ex);
    SetWindowPos(g_esp_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static void CreateEspWindow()
{
    if (g_esp_hwnd) return; /* already open */

    WNDCLASSEXA wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = EspWndProc;
    wc.hInstance     = GetModuleHandle(nullptr);
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "DMA_ESP_WND";
    RegisterClassExA(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    Width  = (float)sw;
    Height = (float)sh;

    g_esp_hwnd = CreateWindowExA(
        WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        "DMA_ESP_WND",
        "DMA ESP",
        WS_POPUP,
        0, 0, sw, sh,
        nullptr, nullptr,
        GetModuleHandle(nullptr),
        nullptr
    );

    SetLayeredWindowAttributes(g_esp_hwnd, 0, 255, LWA_ALPHA);
    ShowWindow(g_esp_hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(g_esp_hwnd);
    ApplyClickThrough(Menu::open.load());

    std::cout << "[+] ESP window opened (" << sw << "x" << sh << ")\n";
}

static void DestroyEspWindow()
{
    if (!g_esp_hwnd) return;
    DestroyWindow(g_esp_hwnd);
    g_esp_hwnd = nullptr;
    UnregisterClassA("DMA_ESP_WND", GetModuleHandle(nullptr));
    std::cout << "[-] ESP window closed.\n";
}

// ---- render loop (owns the window — create, pump, destroy all here) --------

static void RenderThread()
{
    bool menu_applied = Menu::open.load();

    while (g_running.load())
    {
        /* react to main-thread toggle */
        if (g_want_esp.load() && !g_esp_hwnd)
        {
            CreateEspWindow();
            menu_applied = Menu::open.load();
            g_esp_active.store(true);
        }
        else if (!g_want_esp.load() && g_esp_hwnd)
        {
            g_esp_active.store(false);
            DestroyEspWindow();
        }

        if (g_esp_hwnd && g_esp_active.load())
        {
            bool want_menu = Menu::open.load();
            if (want_menu != menu_applied) {
                ApplyClickThrough(want_menu);
                menu_applied = want_menu;
            }

            MSG msg;
            while (PeekMessageA(&msg, g_esp_hwnd, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }

            InvalidateRect(g_esp_hwnd, nullptr, FALSE);
            UpdateWindow(g_esp_hwnd);

            Sleep(4);
        }
        else
        {
            Sleep(50);
        }
    }

    if (g_esp_hwnd)
        DestroyEspWindow();
}

// ---- entry point -----------------------------------------------------------

int main()
{
    timeBeginPeriod(1);
    SetConsoleTitleA("Valorant DMA ESP");

    std::cout << "========================================\n";
    std::cout << "      Valorant DMA Box ESP  (2nd PC)\n";
    std::cout << "========================================\n\n";

    /* 1. load offsets from JSON + saved ESP settings */
    OffsetLoader::Load("offsets.json");
    ConfigIO::Load();

    /* 2. init DMA device */
    std::cout << "[*] Initializing DMA device...\n";
    if (!km::init()) {
        std::cerr << "[!] DMA init failed. Check FPGA connection.\n";
        std::cerr << "    Make sure vmm.dll, leechcore.dll, and FTD3XX.dll are next to the exe.\n";
        system("pause");
        return 1;
    }

    /* 3. wait for Valorant process */
    std::cout << "[*] Waiting for Valorant...\n";
    while (!km::find_process("Valorant-Win64-Shipping.exe")) {
        std::this_thread::sleep_for(std::chrono::seconds(3));
    }
    std::cout << "[+] Found Valorant  (PID " << km::process_id << ")\n";

    /* 4. resolve module base */
    Cache::Core::BaseAdress = km::GetBase();
    if (!Cache::Core::BaseAdress) {
        std::cerr << "[!] Failed to resolve module base.\n";
        system("pause");
        km::shutdown();
        return 1;
    }
    std::cout << "[+] Module base: 0x" << std::hex << Cache::Core::BaseAdress << std::dec << "\n";

    /* 5. start game-data thread */
    std::thread(Loop::Start).detach();
    std::cout << "[+] Game data thread started.\n";

    /* 6. hotkey instructions */
    std::cout << "\n";
    std::cout << "  F1      -  Show ESP window\n";
    std::cout << "  F2      -  Hide ESP window\n";
    std::cout << "  INSERT  -  Menu (toggles, sliders, colours)\n";
    std::cout << "  F4      -  Dump bones to bones_dump.txt (diagnostics)\n";
    std::cout << "  F3      -  Exit\n";
    std::cout << "\n";
    std::cout << "[*] Press F1 when in-game to display ESP.\n";

    /* 7. main hotkey + render loop */
    std::thread renderThread(RenderThread);

    while (g_running.load())
    {
        /* F1 — show ESP */
        if (GetAsyncKeyState(VK_F1) & 1) {
            if (!g_want_esp.load()) {
                g_want_esp.store(true);
                std::cout << "[+] ESP ACTIVE\n";
            }
        }

        /* F2 — hide ESP */
        if (GetAsyncKeyState(VK_F2) & 1) {
            if (g_want_esp.load()) {
                g_want_esp.store(false);
                Menu::open.store(false);
                std::cout << "[-] ESP HIDDEN\n";
            }
        }

        /* INSERT — menu */
        if (GetAsyncKeyState(VK_INSERT) & 1) {
            if (g_want_esp.load()) {
                bool now = !Menu::open.load();
                Menu::open.store(now);
                if (!now) ConfigIO::Save();
                std::cout << (now ? "[+] Menu open\n" : "[-] Menu closed (settings saved)\n");
            }
        }

        /* F4 — dump one enemy's full bone array to bones_dump.txt (read-only diagnostics) */
        if (GetAsyncKeyState(VK_F4) & 1) {
            g_dump_bones.store(true);
            std::cout << "[*] Bone dump requested -> bones_dump.txt (next frame with a readable player)\n";
        }

        /* F3 — exit */
        if (GetAsyncKeyState(VK_F3) & 1) {
            std::cout << "[*] Shutting down...\n";
            g_want_esp.store(false);
            g_running.store(false);
            break;
        }

        Sleep(50);
    }

    /* cleanup — render thread handles its own window destruction */
    if (renderThread.joinable())
        renderThread.join();

    ConfigIO::Save();
    km::shutdown();
    timeEndPeriod(1);

    std::cout << "[+] Done.\n";
    return 0;
}
