#include "Math.h"
#include "../Offsets/Offsets.h"
#include "../DMA/DMA.h"
#include <windows.h>

float Width  = (float)GetSystemMetrics(SM_CXSCREEN);
float Height = (float)GetSystemMetrics(SM_CYSCREEN);

void Camera::GetView()
{
    Cache::View::view = km::RPM<SDK::FMinimalViewInfo>(
        Cache::Game::CameraManager + Offsets::CameraPrivate + 0x10
    );
}

FVector2D Camera::w2s(FVector world_location)
{
    return W2S(Cache::View::view, world_location);
}

// Static instance — no heap allocation, no leak
static Camera s_cam;
Camera* Cam = &s_cam;
