/*
 *  Valorant DMA Box ESP — 2nd-PC program
 *  =======================================
 *  Reads game memory via FPGA DMA (vmm.dll / leechcore.dll / FTD3XX.dll).
 *  Draws coloured ESP boxes on a pure-black fullscreen window.
 *  The hardware fuser chroma-keys the black out to overlay onto the main monitor.
 *
 *  Controls:
 *      F1  — open ESP window  (start drawing)
 *      F2  — close ESP window (stop drawing)
 *      F3  — exit the program
 */

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#include <iostream>
#include <thread>
#include <atomic>
#include <vector>
#include <string>

#include "DMA/DMA.h"
#include "Offsets/Offsets.h"
#include "Offsets/OffsetLoader.h"
#include "Math/Math.h"
#include "PlayerLoop/PlayerLoop.h"

// ---- globals ---------------------------------------------------------------

std::atomic<bool> g_esp_active{false};
static std::atomic<bool> g_running{true};
static std::atomic<bool> g_want_esp{false};   // main thread sets, render thread acts
static HWND g_esp_hwnd = nullptr;

/* BoxData / g_boxes_front / g_boxes_back / g_boxes_dirty from PlayerLoop.h */

// ---- GDI ESP window --------------------------------------------------------

static LRESULT CALLBACK EspWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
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

        /* cached GDI objects */
        static HBRUSH bgBrush  = CreateSolidBrush(RGB(0, 0, 0));
        static HPEN   penBlack = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
        static HPEN   penBox   = CreatePen(PS_SOLID, 2, RGB(240, 44, 86));
        static HBRUSH barBg    = CreateSolidBrush(RGB(20, 20, 20));
        HBRUSH nullBrush = (HBRUSH)GetStockObject(NULL_BRUSH);

        FillRect(s_memDC, &rc, bgBrush);

        if (g_boxes_dirty.exchange(false))
            std::swap(g_boxes_front, g_boxes_back);

        for (auto& b : g_boxes_front)
        {
            float hp = b.health / 100.f;
            if (hp > 1.f) hp = 1.f;

            HPEN oldPen = (HPEN)SelectObject(s_memDC, penBlack);
            SelectObject(s_memDC, nullBrush);
            Rectangle(s_memDC,
                (int)(b.x - 1), (int)(b.y - 1),
                (int)(b.x + b.w + 1), (int)(b.y + b.h + 1));
            Rectangle(s_memDC,
                (int)(b.x + 1), (int)(b.y + 1),
                (int)(b.x + b.w - 1), (int)(b.y + b.h - 1));

            SelectObject(s_memDC, penBox);
            Rectangle(s_memDC,
                (int)b.x, (int)b.y,
                (int)(b.x + b.w), (int)(b.y + b.h));
            SelectObject(s_memDC, oldPen);

            float barX = b.x - 6.f;
            float barTop = b.y;
            float barBot = b.y + b.h;
            float fillTop = barBot - b.h * hp;

            RECT barRect = { (int)(barX - 1), (int)(barTop - 1), (int)(barX + 4), (int)(barBot + 1) };
            FillRect(s_memDC, &barRect, barBg);

            int r = (int)(255 * (1.f - hp));
            int g = (int)(255 * hp);
            HBRUSH barFill = CreateSolidBrush(RGB(r, g, 0));
            RECT fillRect = { (int)barX, (int)fillTop, (int)(barX + 3), (int)barBot };
            FillRect(s_memDC, &fillRect, barFill);
            DeleteObject(barFill);
        }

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

static void CreateEspWindow()
{
    if (g_esp_hwnd) return; /* already open */

    WNDCLASSEXA wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = EspWndProc;
    wc.hInstance      = GetModuleHandle(nullptr);
    wc.hCursor        = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName  = "DMA_ESP_WND";
    RegisterClassExA(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    Width  = (float)sw;
    Height = (float)sh;

    g_esp_hwnd = CreateWindowExA(
        WS_EX_TOPMOST,
        "DMA_ESP_WND",
        "DMA ESP",
        WS_POPUP,
        0, 0, sw, sh,
        nullptr, nullptr,
        GetModuleHandle(nullptr),
        nullptr
    );

    ShowWindow(g_esp_hwnd, SW_SHOW);
    UpdateWindow(g_esp_hwnd);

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
    while (g_running.load())
    {
        /* react to main-thread toggle */
        if (g_want_esp.load() && !g_esp_hwnd)
        {
            CreateEspWindow();
            g_esp_active.store(true);
        }
        else if (!g_want_esp.load() && g_esp_hwnd)
        {
            g_esp_active.store(false);
            DestroyEspWindow();
        }

        if (g_esp_hwnd && g_esp_active.load())
        {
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

    /* 1. load offsets from JSON */
    OffsetLoader::Load("offsets.json");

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

    /* 5. start game-data thread (stored so we can join before shutdown) */
    std::thread gameThread(Loop::Start);
    std::cout << "[+] Game data thread started.\n";

    /* 6. hotkey instructions */
    std::cout << "\n";
    std::cout << "  F1  -  Show ESP window\n";
    std::cout << "  F2  -  Hide ESP window\n";
    std::cout << "  F3  -  Exit\n";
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
                std::cout << "[-] ESP HIDDEN\n";
            }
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

    /* cleanup — stop game thread first, then render thread, then DMA */
    Loop::Stop();
    if (gameThread.joinable())
        gameThread.join();
    std::cout << "[+] Game thread stopped.\n";

    if (renderThread.joinable())
        renderThread.join();
    std::cout << "[+] Render thread stopped.\n";

    km::shutdown();
    timeEndPeriod(1);

    std::cout << "[+] Done.\n";
    return 0;
}
