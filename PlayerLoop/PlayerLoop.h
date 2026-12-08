#pragma once

#include "../DMA/DMA.h"
#include "../Offsets/Offsets.h"

#include <iostream>
#include <thread>
#include <vector>
#include <atomic>

struct BoxData {
    float x, y, w, h;
    float health;
};

extern std::vector<BoxData> g_boxes_front;
extern std::vector<BoxData> g_boxes_back;
extern std::atomic<bool>    g_boxes_dirty;

namespace Loop {
    void Start();
    void Stop();   // signal the game thread to exit
    bool Running(); // check if game thread is still running
}

namespace RenderLoop {
    void Draw();
}
