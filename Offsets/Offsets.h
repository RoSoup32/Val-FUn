#pragma once
#include <cstdint>
#include "../Math/Math.h"

inline bool Debug = false;

// ---- runtime cache (populated by PlayerLoop) --------------------------------
namespace Cache {
    namespace Core {
        inline uint64_t BaseAdress;
        inline uint64_t ControlRegister3;
    }
    namespace Game {
        inline uintptr_t UWorld;
        inline uintptr_t GameInstance;
        inline uintptr_t GameState;
        inline uintptr_t LocalPlayerArray;
        inline uintptr_t PlayerController;
        inline uintptr_t APawn;
        inline uintptr_t RootComponent;
        inline FVector   RelativeLocation;
        inline uintptr_t CameraManager;
        inline uintptr_t PlayerStateArray;

        inline uintptr_t PlayerArray;
        inline int        PlayerCount;
    }

    namespace View {
        inline SDK::FMinimalViewInfo view;
    }
}

// ---- offsets — loaded at runtime from offsets.json --------------------------
namespace Offsets {
    // Patch updated from test111 — GWorldState key=0, single-deref
    inline uintptr_t UWorld            = 0xD727560;
    inline uintptr_t GameInstance      = 0x1D8;
    inline uintptr_t GameState         = 0x178;
    inline uintptr_t LocalPlayerArray  = 0x40;
    inline uintptr_t PlayerController  = 0x38;
    inline uintptr_t APawn             = 0x518;
    inline uintptr_t RootComponent     = 0x290;
    inline uintptr_t RelativeLocation  = 0x170;
    inline uintptr_t CameraManager     = 0x528;
    inline uintptr_t CameraPrivate     = 0x17B0;
    inline uintptr_t PlayerStateArray  = 0x480;
    inline uintptr_t SpawnedCharacter  = 0xBC8;
    inline uintptr_t PawnPrivate       = 0x4E8;
    inline uintptr_t DamageHandler     = 0xC70;
    inline uintptr_t Health            = 0x200;
    inline uintptr_t WasAlly           = 0xF58;
    inline uintptr_t PersistentLevel   = 0x38;
    inline uintptr_t ActorArray        = 0xA0;
    inline uintptr_t Mesh              = 0x4F0;
    inline uintptr_t ComponentToWorld  = 0x300;
    inline uintptr_t LastRenderTime    = 0x4AC;
    inline uintptr_t BoneArray         = 0x760;
    inline uintptr_t BoneCount         = 0x768;
    inline uintptr_t BoneArrayCache    = 0x770;
}

namespace Player {
}