#pragma once
#include <Windows.h>
#include <atomic>
#include <fstream>
#include <string>

inline float Width  = 1920.f;
inline float Height = 1080.f;

enum PaletteIdx { CLR_RED, CLR_GREEN, CLR_BLUE, CLR_YELLOW, CLR_CYAN, CLR_MAGENTA, CLR_WHITE, CLR_ORANGE, CLR_MAX };

inline COLORREF PaletteColor(int idx)
{
    static const COLORREF pal[] = {
        RGB(255,50,50),
        RGB(50,255,50),
        RGB(50,120,255),
        RGB(255,255,50),
        RGB(50,255,255),
        RGB(255,50,255),
        RGB(255,255,255),
        RGB(255,165,0),
    };
    if (idx < 0 || idx >= CLR_MAX) return RGB(255,255,255);
    return pal[idx];
}

struct Config
{
    bool  box          = true;
    int   boxStyle     = 1;
    float boxThick     = 1.f;
    bool  boxFill      = false;

    bool  skeleton     = true;
    float skelThick    = 1.f;

    bool  headDot      = true;
    bool  snaplines    = false;
    int   snapOrigin   = 0;

    bool  healthBar    = true;
    bool  healthText   = false;
    bool  distance     = true;
    bool  crosshair    = true;
    bool  enemyCount   = true;
    bool  showStats    = true;
    bool  visCheck     = true;

    bool  showAllies   = false;
    bool  onlyVisible  = false;
    bool  needSkeleton = false;
    float maxDist      = 500.f;
    float visGraceMs   = 200.f;

    int   enemyColor   = CLR_RED;
    int   allyColor    = CLR_GREEN;
    int   visColor     = CLR_YELLOW;
    int   skelColor    = CLR_WHITE;
    int   headColor    = CLR_CYAN;

    float updateMs     = 5.f;
};

inline Config g_cfg;

namespace ConfigIO
{
    inline std::string path = "esp_config.ini";

    inline void Save()
    {
        std::ofstream f(path);
        if (!f.is_open()) return;
        f << "showAllies="  << g_cfg.showAllies    << "\n";
        f << "onlyVisible=" << g_cfg.onlyVisible   << "\n";
        f << "needSkeleton="<< g_cfg.needSkeleton  << "\n";
        f << "maxDist="     << g_cfg.maxDist       << "\n";
        f << "visGraceMs="  << g_cfg.visGraceMs    << "\n";
        f << "box="         << g_cfg.box          << "\n";
        f << "boxStyle="    << g_cfg.boxStyle      << "\n";
        f << "boxThick="    << g_cfg.boxThick      << "\n";
        f << "boxFill="     << g_cfg.boxFill       << "\n";
        f << "skeleton="    << g_cfg.skeleton      << "\n";
        f << "skelThick="   << g_cfg.skelThick     << "\n";
        f << "headDot="     << g_cfg.headDot       << "\n";
        f << "snaplines="   << g_cfg.snaplines     << "\n";
        f << "snapOrigin="  << g_cfg.snapOrigin    << "\n";
        f << "healthBar="   << g_cfg.healthBar     << "\n";
        f << "healthText="  << g_cfg.healthText    << "\n";
        f << "distance="    << g_cfg.distance      << "\n";
        f << "crosshair="   << g_cfg.crosshair     << "\n";
        f << "enemyCount="  << g_cfg.enemyCount    << "\n";
        f << "showStats="   << g_cfg.showStats     << "\n";
        f << "visCheck="    << g_cfg.visCheck       << "\n";
        f << "enemyColor="  << g_cfg.enemyColor    << "\n";
        f << "allyColor="   << g_cfg.allyColor     << "\n";
        f << "visColor="    << g_cfg.visColor       << "\n";
        f << "skelColor="   << g_cfg.skelColor     << "\n";
        f << "headColor="   << g_cfg.headColor     << "\n";
        f << "updateMs="    << g_cfg.updateMs      << "\n";
    }

    inline void Load()
    {
        std::ifstream f(path);
        if (!f.is_open()) return;
        std::string line;
        while (std::getline(f, line)) {
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            try {
                if (k == "showAllies")  g_cfg.showAllies  = std::stoi(v) != 0;
                if (k == "onlyVisible") g_cfg.onlyVisible = std::stoi(v) != 0;
                if (k == "needSkeleton")g_cfg.needSkeleton= std::stoi(v) != 0;
                if (k == "maxDist")     g_cfg.maxDist     = std::stof(v);
                if (k == "visGraceMs")  g_cfg.visGraceMs  = std::stof(v);
                if (k == "box")         g_cfg.box         = std::stoi(v) != 0;
                if (k == "boxStyle")    g_cfg.boxStyle    = std::stoi(v);
                if (k == "boxThick")    g_cfg.boxThick    = std::stof(v);
                if (k == "boxFill")     g_cfg.boxFill     = std::stoi(v) != 0;
                if (k == "skeleton")    g_cfg.skeleton    = std::stoi(v) != 0;
                if (k == "skelThick")   g_cfg.skelThick   = std::stof(v);
                if (k == "headDot")     g_cfg.headDot     = std::stoi(v) != 0;
                if (k == "snaplines")   g_cfg.snaplines   = std::stoi(v) != 0;
                if (k == "snapOrigin")  g_cfg.snapOrigin  = std::stoi(v);
                if (k == "healthBar")   g_cfg.healthBar   = std::stoi(v) != 0;
                if (k == "healthText")  g_cfg.healthText  = std::stoi(v) != 0;
                if (k == "distance")    g_cfg.distance    = std::stoi(v) != 0;
                if (k == "crosshair")   g_cfg.crosshair   = std::stoi(v) != 0;
                if (k == "enemyCount")  g_cfg.enemyCount  = std::stoi(v) != 0;
                if (k == "showStats")   g_cfg.showStats   = std::stoi(v) != 0;
                if (k == "visCheck")    g_cfg.visCheck    = std::stoi(v) != 0;
                if (k == "enemyColor")  g_cfg.enemyColor  = std::stoi(v);
                if (k == "allyColor")   g_cfg.allyColor   = std::stoi(v);
                if (k == "visColor")    g_cfg.visColor    = std::stoi(v);
                if (k == "skelColor")   g_cfg.skelColor   = std::stoi(v);
                if (k == "headColor")   g_cfg.headColor   = std::stoi(v);
                if (k == "updateMs")    g_cfg.updateMs    = std::stof(v);
            } catch (...) {}
        }
    }
}
