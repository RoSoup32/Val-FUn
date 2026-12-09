#pragma once
#include <Windows.h>
#include <atomic>
#include <string>
#include <vector>
#include <algorithm>
#include "Config.h"

namespace Menu
{
    inline std::atomic<bool> open{false};

    inline HFONT s_font = nullptr;

    inline HFONT Font()
    {
        if (!s_font)
            s_font = CreateFontA(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Consolas");
        return s_font;
    }

    inline void Txt(HDC dc, int x, int y, int w, const char* text, COLORREF c, UINT fmt = DT_LEFT)
    {
        SetTextColor(dc, c);
        RECT r = { x, y, x + w, y + 20 };
        DrawTextA(dc, text, -1, &r, fmt | DT_NOCLIP | DT_SINGLELINE);
    }

    inline int   mx = 0, my = 0;
    inline bool  dragging = false;
    inline int   dragOX = 0, dragOY = 0;
    inline int   panelX = 50, panelY = 50;
    inline const int panelW = 260, panelH = 620;

    struct MenuItem {
        std::string label;
        enum Type { TOGGLE, SLIDER_F, SLIDER_I, COLOR_PICK } type;
        void* ptr;
        float mn, mx_v, step;
    };

    inline std::vector<MenuItem> items;
    inline bool inited = false;

    inline void InitItems()
    {
        if (inited) return;
        inited = true;
        items.push_back({"Show Allies",   MenuItem::TOGGLE,    &g_cfg.showAllies,   0,0,0});
        items.push_back({"Only Visible",  MenuItem::TOGGLE,    &g_cfg.onlyVisible,  0,0,0});
        items.push_back({"Need Skeleton", MenuItem::TOGGLE,    &g_cfg.needSkeleton, 0,0,0});
        items.push_back({"Max Dist",      MenuItem::SLIDER_F,  &g_cfg.maxDist,      50, 500, 50});
        items.push_back({"Vis Grace Ms",  MenuItem::SLIDER_F,  &g_cfg.visGraceMs,   50, 1000, 50});
        items.push_back({"Box ESP",       MenuItem::TOGGLE,    &g_cfg.box,        0,0,0});
        items.push_back({"Box Style",     MenuItem::SLIDER_I,  &g_cfg.boxStyle,   0, 1, 1});
        items.push_back({"Box Thickness", MenuItem::SLIDER_F,  &g_cfg.boxThick,   1, 5, 0.5f});
        items.push_back({"Box Fill",      MenuItem::TOGGLE,    &g_cfg.boxFill,    0,0,0});
        items.push_back({"Skeleton",      MenuItem::TOGGLE,    &g_cfg.skeleton,   0,0,0});
        items.push_back({"Skel Thick",    MenuItem::SLIDER_F,  &g_cfg.skelThick,  1, 5, 0.5f});
        items.push_back({"Head Dot",      MenuItem::TOGGLE,    &g_cfg.headDot,    0,0,0});
        items.push_back({"Snap Lines",    MenuItem::TOGGLE,    &g_cfg.snaplines,  0,0,0});
        items.push_back({"Snap Origin",   MenuItem::SLIDER_I,  &g_cfg.snapOrigin, 0, 2, 1});
        items.push_back({"Health Bar",    MenuItem::TOGGLE,    &g_cfg.healthBar,  0,0,0});
        items.push_back({"Health Text",   MenuItem::TOGGLE,    &g_cfg.healthText, 0,0,0});
        items.push_back({"Distance",      MenuItem::TOGGLE,    &g_cfg.distance,   0,0,0});
        items.push_back({"Crosshair",     MenuItem::TOGGLE,    &g_cfg.crosshair,  0,0,0});
        items.push_back({"Enemy Count",   MenuItem::TOGGLE,    &g_cfg.enemyCount, 0,0,0});
        items.push_back({"Show Stats",    MenuItem::TOGGLE,    &g_cfg.showStats,  0,0,0});
        items.push_back({"Vis Check",     MenuItem::TOGGLE,    &g_cfg.visCheck,   0,0,0});
        items.push_back({"Enemy Color",   MenuItem::SLIDER_I,  &g_cfg.enemyColor, 0, CLR_MAX-1, 1});
        items.push_back({"Ally Color",    MenuItem::SLIDER_I,  &g_cfg.allyColor,  0, CLR_MAX-1, 1});
        items.push_back({"Vis Color",     MenuItem::SLIDER_I,  &g_cfg.visColor,   0, CLR_MAX-1, 1});
        items.push_back({"Skel Color",    MenuItem::SLIDER_I,  &g_cfg.skelColor,  0, CLR_MAX-1, 1});
        items.push_back({"Head Color",    MenuItem::SLIDER_I,  &g_cfg.headColor,  0, CLR_MAX-1, 1});
        items.push_back({"Update Ms",     MenuItem::SLIDER_F,  &g_cfg.updateMs,   1, 50, 1});
    }

    inline void Draw(HDC dc)
    {
        if (!open.load()) return;
        InitItems();

        HBRUSH bg = CreateSolidBrush(RGB(15, 15, 15));
        RECT panel = { panelX, panelY, panelX + panelW, panelY + panelH };
        FillRect(dc, &panel, bg);
        DeleteObject(bg);

        HPEN border = CreatePen(PS_SOLID, 1, RGB(80, 80, 80));
        HPEN oldP = (HPEN)SelectObject(dc, border);
        HBRUSH oldB = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, panelX, panelY, panelX + panelW, panelY + panelH);
        SelectObject(dc, oldB);
        SelectObject(dc, oldP);
        DeleteObject(border);

        HBRUSH titleBg = CreateSolidBrush(RGB(30, 30, 30));
        RECT titleR = { panelX, panelY, panelX + panelW, panelY + 24 };
        FillRect(dc, &titleR, titleBg);
        DeleteObject(titleBg);

        SelectObject(dc, Font());
        SetBkMode(dc, TRANSPARENT);
        Txt(dc, panelX + 8, panelY + 4, panelW - 16, "DMA ESP Settings", RGB(200, 200, 200), DT_LEFT);

        int y = panelY + 30;
        for (auto& it : items) {
            if (it.type == MenuItem::TOGGLE) {
                bool val = *(bool*)it.ptr;
                COLORREF c = val ? RGB(80, 255, 80) : RGB(180, 60, 60);
                Txt(dc, panelX + 10, y, panelW - 20, it.label.c_str(), RGB(200, 200, 200));
                Txt(dc, panelX + panelW - 50, y, 40, val ? "ON" : "OFF", c, DT_RIGHT);
            }
            else if (it.type == MenuItem::SLIDER_F) {
                float val = *(float*)it.ptr;
                char buf[32]; snprintf(buf, sizeof(buf), "%.1f", val);
                Txt(dc, panelX + 10, y, panelW - 20, it.label.c_str(), RGB(200, 200, 200));
                Txt(dc, panelX + panelW - 60, y, 50, buf, RGB(150, 200, 255), DT_RIGHT);
            }
            else if (it.type == MenuItem::SLIDER_I) {
                int val = *(int*)it.ptr;
                char buf[32]; snprintf(buf, sizeof(buf), "%d", val);
                Txt(dc, panelX + 10, y, panelW - 20, it.label.c_str(), RGB(200, 200, 200));
                Txt(dc, panelX + panelW - 60, y, 50, buf, RGB(150, 200, 255), DT_RIGHT);
            }
            y += 20;
        }
    }

    inline bool InTitle(int x, int y)
    {
        return x >= panelX && x <= panelX + panelW && y >= panelY && y <= panelY + 24;
    }

    inline int HitRow(int x, int y)
    {
        if (x < panelX || x > panelX + panelW) return -1;
        int ry = y - (panelY + 30);
        if (ry < 0) return -1;
        int row = ry / 20;
        if (row < 0 || row >= (int)items.size()) return -1;
        return row;
    }

    inline void OnMove(LPARAM lp)
    {
        mx = LOWORD(lp); my = HIWORD(lp);
        if (dragging) {
            panelX = mx - dragOX;
            panelY = my - dragOY;
        }
    }

    inline void OnLDown(LPARAM lp)
    {
        int x = LOWORD(lp), y = HIWORD(lp);
        if (!open.load()) return;
        InitItems();
        if (InTitle(x, y)) {
            dragging = true;
            dragOX = x - panelX;
            dragOY = y - panelY;
            return;
        }
        int row = HitRow(x, y);
        if (row < 0) return;
        auto& it = items[row];
        if (it.type == MenuItem::TOGGLE) {
            *(bool*)it.ptr = !*(bool*)it.ptr;
        }
        else if (it.type == MenuItem::SLIDER_F) {
            *(float*)it.ptr = std::min(it.mx_v, *(float*)it.ptr + it.step);
        }
        else if (it.type == MenuItem::SLIDER_I) {
            *(int*)it.ptr = std::min((int)it.mx_v, *(int*)it.ptr + (int)it.step);
        }
    }

    inline void OnLUp(LPARAM lp)
    {
        dragging = false;
    }

    inline void OnRDown(LPARAM lp)
    {
        if (!open.load()) return;
        InitItems();
        int x = LOWORD(lp), y = HIWORD(lp);
        int row = HitRow(x, y);
        if (row < 0) return;
        auto& it = items[row];
        if (it.type == MenuItem::SLIDER_F) {
            *(float*)it.ptr = std::max(it.mn, *(float*)it.ptr - it.step);
        }
        else if (it.type == MenuItem::SLIDER_I) {
            *(int*)it.ptr = std::max((int)it.mn, *(int*)it.ptr - (int)it.step);
        }
    }
}
