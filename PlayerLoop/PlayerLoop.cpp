#include "PlayerLoop.h"
#include "../Math/Math.h"
#include <algorithm>
#include <atomic>
#include <cstdio>

extern std::atomic<bool> g_esp_active;

// Diagnostic logging — prints every N ticks so it doesn't spam
static int s_logTick = 0;
static constexpr int LOG_INTERVAL = 300; // ~3 seconds at 10ms tick

// Stop flag so the game thread can be joined cleanly on shutdown
static std::atomic<bool> s_stop{false};
static std::atomic<bool> s_running{false};

std::vector<BoxData> g_boxes_front;
std::vector<BoxData> g_boxes_back;
std::atomic<bool>    g_boxes_dirty{false};

/*
 *  RenderLoop::Draw — uses scatter reads to batch DMA requests.
 *  4 scatter passes instead of N*7 individual reads.
 */
void RenderLoop::Draw()
{
    if (!g_esp_active.load())
        return;
    if (!Cache::Game::UWorld || !Cache::Game::GameState)
        return;
    if (!Cache::Game::PlayerArray || Cache::Game::PlayerCount <= 0 || Cache::Game::PlayerCount > 64)
        return;

    // Sanity: skip if camera view is garbage (no valid projection possible)
    if (Cache::View::view.FOV < 1.0f || Cache::View::view.FOV > 170.0f)
        return;
    if (Cache::View::view.Location.x == 0.0 &&
        Cache::View::view.Location.y == 0.0 &&
        Cache::View::view.Location.z == 0.0)
        return;

    int count = Cache::Game::PlayerCount;
    auto scatter = km::CreateScatterHandle();

    if (!scatter)
    {
        // Fallback: individual reads (slow path)
        std::vector<BoxData> tmp;
        tmp.reserve(count);

        for (int i = 0; i < count; ++i) {
            uintptr_t player_state = km::RPM<uintptr_t>(Cache::Game::PlayerArray + (i * sizeof(uintptr_t)));
            if (!player_state) continue;

            uintptr_t pawn = km::RPM<uintptr_t>(player_state + Offsets::SpawnedCharacter);
            if (!pawn) pawn = km::RPM<uintptr_t>(player_state + Offsets::PawnPrivate);
            if (!pawn || pawn == Cache::Game::APawn) continue;

            uint8_t was_ally = km::RPM<uint8_t>(pawn + Offsets::WasAlly);
            if (was_ally) continue;

            uintptr_t damage_handler = km::RPM<uintptr_t>(pawn + Offsets::DamageHandler);
            if (!damage_handler) continue;
            float health = km::RPM<float>(damage_handler + Offsets::Health);
            if (health <= 0.f || health > 200.f) continue;

            uintptr_t root_component = km::RPM<uintptr_t>(pawn + Offsets::RootComponent);
            if (!root_component) continue;
            FVector root_pos = km::RPM<FVector>(root_component + Offsets::RelativeLocation);
            if (root_pos.x == 0.0 && root_pos.y == 0.0 && root_pos.z == 0.0) continue;

            FVector head_pos_3d(root_pos.x, root_pos.y, root_pos.z + 90.0);
            FVector foot_pos_3d(root_pos.x, root_pos.y, root_pos.z - 100.0);
            FVector2D head_2d = Cam->w2s(head_pos_3d);
            FVector2D foot_2d = Cam->w2s(foot_pos_3d);
            if (head_2d.x < 0.0 || head_2d.y < 0.0 || foot_2d.x < 0.0 || foot_2d.y < 0.0) continue;

            float box_h = (float)(foot_2d.y - head_2d.y);
            if (box_h < 4.0f || box_h > Height) continue;
            float box_w = box_h * 0.4f;

            tmp.push_back({ (float)head_2d.x - box_w * 0.5f, (float)head_2d.y, box_w, box_h, health });
        }

        g_boxes_back = std::move(tmp);
        g_boxes_dirty.store(true);
        return;
    }

    // --- Scatter path: batch reads per pointer-chain level ---

    std::vector<uintptr_t> player_states(count, 0);
    std::vector<uintptr_t> spawned_chars(count, 0);
    std::vector<uintptr_t> pawn_privates(count, 0);
    std::vector<uintptr_t> pawns(count, 0);
    std::vector<uintptr_t> damage_handlers(count, 0);
    std::vector<uintptr_t> root_components(count, 0);
    std::vector<uint8_t>   was_ally(count, 0);
    std::vector<float>     healths(count, 0.f);
    std::vector<FVector>   positions(count);

    // Pass 1: read all player_state pointers from the array
    for (int i = 0; i < count; i++)
        km::AddScatterRead(scatter, Cache::Game::PlayerArray + i * sizeof(uintptr_t), &player_states[i]);
    km::ExecuteScatterRead(scatter);

    // Pass 2: read SpawnedCharacter + PawnPrivate from each valid player_state
    for (int i = 0; i < count; i++) {
        if (!player_states[i]) continue;
        km::AddScatterRead(scatter, player_states[i] + Offsets::SpawnedCharacter, &spawned_chars[i]);
        km::AddScatterRead(scatter, player_states[i] + Offsets::PawnPrivate, &pawn_privates[i]);
    }
    km::ExecuteScatterRead(scatter);

    for (int i = 0; i < count; i++)
        pawns[i] = spawned_chars[i] ? spawned_chars[i] : pawn_privates[i];

    // Pass 3: read DamageHandler + RootComponent from each valid pawn
    for (int i = 0; i < count; i++) {
        if (!pawns[i] || pawns[i] == Cache::Game::APawn) continue;
        km::AddScatterRead(scatter, pawns[i] + Offsets::DamageHandler, &damage_handlers[i]);
        km::AddScatterRead(scatter, pawns[i] + Offsets::RootComponent, &root_components[i]);
        km::AddScatterRead(scatter, pawns[i] + Offsets::WasAlly, &was_ally[i]);
    }
    km::ExecuteScatterRead(scatter);

    // Pass 4: read Health + RelativeLocation
    for (int i = 0; i < count; i++) {
        if (!damage_handlers[i] && !root_components[i]) continue;
        if (damage_handlers[i])
            km::AddScatterRead(scatter, damage_handlers[i] + Offsets::Health, &healths[i]);
        if (root_components[i])
            km::AddScatterRead(scatter, root_components[i] + Offsets::RelativeLocation, &positions[i]);
    }
    km::ExecuteScatterRead(scatter);

    km::CloseScatterHandle(scatter);

    // Build boxes from gathered data
    std::vector<BoxData> tmp;
    tmp.reserve(count);

    bool shouldLog = (s_logTick % LOG_INTERVAL < 2);
    int dbg_noPawn = 0, dbg_self = 0, dbg_ally = 0, dbg_dead = 0;
    int dbg_noRoot = 0, dbg_zeroPos = 0, dbg_offscreen = 0, dbg_badSize = 0;
    int dbg_drawn = 0;

    for (int i = 0; i < count; i++)
    {
        if (!pawns[i]) { dbg_noPawn++; continue; }
        if (pawns[i] == Cache::Game::APawn) { dbg_self++; continue; }
        if (was_ally[i]) { dbg_ally++; continue; }
        if (healths[i] <= 0.f || healths[i] > 200.f) { dbg_dead++; continue; }

        FVector& pos = positions[i];
        if (pos.x == 0.0 && pos.y == 0.0 && pos.z == 0.0) { dbg_zeroPos++; continue; }

        FVector head_pos_3d(pos.x, pos.y, pos.z + 90.0);
        FVector foot_pos_3d(pos.x, pos.y, pos.z - 100.0);

        FVector2D head_2d = Cam->w2s(head_pos_3d);
        FVector2D foot_2d = Cam->w2s(foot_pos_3d);

        if (head_2d.x < 0.0 || head_2d.y < 0.0 || foot_2d.x < 0.0 || foot_2d.y < 0.0)
        {
            dbg_offscreen++;
            if (shouldLog && dbg_offscreen <= 2) {
                std::printf("[Draw] i=%d offscreen: head=(%.0f,%.0f) foot=(%.0f,%.0f) pos=(%.0f,%.0f,%.0f)\n",
                    i, head_2d.x, head_2d.y, foot_2d.x, foot_2d.y, pos.x, pos.y, pos.z);
                std::fflush(stdout);
            }
            continue;
        }

        float box_h = (float)(foot_2d.y - head_2d.y);
        if (box_h < 4.0f || box_h > Height) { dbg_badSize++; continue; }

        float box_w = box_h * 0.4f;
        float x = (float)head_2d.x - box_w * 0.5f;
        float y = (float)head_2d.y;

        tmp.push_back({ x, y, box_w, box_h, healths[i] });
        dbg_drawn++;
    }

    if (shouldLog) {
        std::printf("[Draw] players=%d  noPawn=%d  self=%d  ally=%d  dead=%d  zeroPos=%d  offscreen=%d  badSize=%d  DRAWN=%d\n",
            count, dbg_noPawn, dbg_self, dbg_ally, dbg_dead, dbg_zeroPos, dbg_offscreen, dbg_badSize, dbg_drawn);
        std::fflush(stdout);
    }

    g_boxes_back = std::move(tmp);
    g_boxes_dirty.store(true);
}

/*
 *  Loop::Start — runs on its own thread.
 *  Walks the UE pointer chain and caches world/player state every tick.
 */
void Loop::Start()
{
    s_stop.store(false);
    s_running.store(true);

    std::printf("[Loop] Game thread started. Base=0x%llX  UWorld offset=0x%llX\n",
        (unsigned long long)Cache::Core::BaseAdress,
        (unsigned long long)Offsets::UWorld);
    std::fflush(stdout);

    while (!s_stop.load(std::memory_order_relaxed))
    {
        bool shouldLog = (s_logTick % LOG_INTERVAL == 0);
        s_logTick++;

        // GWorldState key=0 on 13.11 — state[0] IS the UWorld pointer (no encryption)
        // Single read + strip UE tag bit at bit 0
        uintptr_t rawUWorld = km::RPM<uintptr_t>(Cache::Core::BaseAdress + Offsets::UWorld);
        Cache::Game::UWorld = rawUWorld & ~1ULL;

        if (!Cache::Game::UWorld) {
            if (shouldLog) {
                std::printf("[Loop] UWorld=NULL (raw=0x%llX) — waiting...\n",
                    (unsigned long long)rawUWorld);
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        Cache::Game::GameInstance = km::RPM<uintptr_t>(Cache::Game::UWorld + Offsets::GameInstance);
        Cache::Game::GameState   = km::RPM<uintptr_t>(Cache::Game::UWorld + Offsets::GameState);

        // Null-guard the local player chain — lobby/loading has these as 0
        if (!Cache::Game::GameInstance || !Cache::Game::GameState) {
            if (shouldLog) {
                std::printf("[Loop] GI=0x%llX GS=0x%llX — not in game yet\n",
                    (unsigned long long)Cache::Game::GameInstance,
                    (unsigned long long)Cache::Game::GameState);
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        auto LocalPlayerArray = km::RPM<uintptr_t>(Cache::Game::GameInstance + Offsets::LocalPlayerArray);
        if (!LocalPlayerArray) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        Cache::Game::LocalPlayerArray = km::RPM<uintptr_t>(LocalPlayerArray);
        if (!Cache::Game::LocalPlayerArray) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        Cache::Game::PlayerController = km::RPM<uintptr_t>(Cache::Game::LocalPlayerArray + Offsets::PlayerController);
        if (!Cache::Game::PlayerController) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        Cache::Game::APawn            = km::RPM<uintptr_t>(Cache::Game::PlayerController + Offsets::APawn);
        Cache::Game::CameraManager    = km::RPM<uintptr_t>(Cache::Game::PlayerController + Offsets::CameraManager);

        // Only read position/camera if we have valid pointers
        if (Cache::Game::APawn) {
            Cache::Game::RootComponent    = km::RPM<uintptr_t>(Cache::Game::APawn + Offsets::RootComponent);
            if (Cache::Game::RootComponent)
                Cache::Game::RelativeLocation = km::RPM<FVector>(Cache::Game::RootComponent + Offsets::RelativeLocation);
        }

        // Only update camera if CameraManager is valid — prevents garbage view
        if (Cache::Game::CameraManager)
            Cam->GetView();

        Cache::Game::PlayerArray = km::RPM<uintptr_t>(Cache::Game::GameState + Offsets::PlayerStateArray);
        Cache::Game::PlayerCount = km::RPM<int>(Cache::Game::GameState + Offsets::PlayerStateArray + 0x8);

        // Clamp player count to sane range
        if (Cache::Game::PlayerCount < 0) Cache::Game::PlayerCount = 0;
        if (Cache::Game::PlayerCount > 64) Cache::Game::PlayerCount = 0;

        if (shouldLog) {
            std::printf("[Loop] UWorld=0x%llX  GI=0x%llX  GS=0x%llX  PC=0x%llX  Pawn=0x%llX\n",
                (unsigned long long)Cache::Game::UWorld,
                (unsigned long long)Cache::Game::GameInstance,
                (unsigned long long)Cache::Game::GameState,
                (unsigned long long)Cache::Game::PlayerController,
                (unsigned long long)Cache::Game::APawn);
            std::printf("[Loop] CamMgr=0x%llX  PlayerArr=0x%llX  Count=%d\n",
                (unsigned long long)Cache::Game::CameraManager,
                (unsigned long long)Cache::Game::PlayerArray,
                Cache::Game::PlayerCount);
            std::printf("[Loop] Camera: Loc=(%.1f, %.1f, %.1f)  Rot=(%.1f, %.1f, %.1f)  FOV=%.1f\n",
                Cache::View::view.Location.x,
                Cache::View::view.Location.y,
                Cache::View::view.Location.z,
                Cache::View::view.Rotation.x,
                Cache::View::view.Rotation.y,
                Cache::View::view.Rotation.z,
                Cache::View::view.FOV);
            std::printf("[Loop] MyPos=(%.1f, %.1f, %.1f)\n",
                Cache::Game::RelativeLocation.x,
                Cache::Game::RelativeLocation.y,
                Cache::Game::RelativeLocation.z);
            std::fflush(stdout);
        }

        RenderLoop::Draw();

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    s_running.store(false);
    std::printf("[Loop] Game thread stopped.\n");
    std::fflush(stdout);
}

void Loop::Stop()
{
    s_stop.store(true);
}

bool Loop::Running()
{
    return s_running.load();
}
