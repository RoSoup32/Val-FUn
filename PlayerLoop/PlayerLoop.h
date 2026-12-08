#pragma once

#include "../DMA/DMA.h"
#include "../Offsets/Offsets.h"

#include <iostream>
#include <thread>
#include <vector>
#include <atomic>
#include <mutex>

struct BoneLine { float x1, y1, x2, y2; };

struct BoxData {
    float x, y, w, h;
    float health;
    float dist = 0.f;
    bool  ally = false;
    bool  visible = false;
    std::vector<BoneLine> bones;
    bool  has_skeleton = false;
    bool  has_head = false;
    float hx = 0.f, hy = 0.f;
};

extern std::vector<BoxData> g_boxes_front;
extern std::vector<BoxData> g_boxes_back;
extern std::atomic<bool>    g_boxes_dirty;
extern std::mutex           g_boxes_mtx;
extern std::atomic<int>     g_loop_hz;
extern std::atomic<int>     g_enemy_count;
extern std::atomic<bool>    g_dump_bones;   /* F4: write bones_dump.txt from the next frame */

namespace Loop {
    void Start();
}

namespace RenderLoop {
    void Draw();
}
