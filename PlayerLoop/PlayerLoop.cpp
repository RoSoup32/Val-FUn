#include "PlayerLoop.h"
#include "../Math/Math.h"
#include <algorithm>
#include <atomic>

extern std::atomic<bool> g_esp_active;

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

    for (int i = 0; i < count; i++)
    {
        if (!pawns[i] || pawns[i] == Cache::Game::APawn) continue;
        if (was_ally[i]) continue;
        if (healths[i] <= 0.f || healths[i] > 200.f) continue;

        FVector& pos = positions[i];
        if (pos.x == 0.0 && pos.y == 0.0 && pos.z == 0.0) continue;

        FVector head_pos_3d(pos.x, pos.y, pos.z + 90.0);
        FVector foot_pos_3d(pos.x, pos.y, pos.z - 100.0);

        FVector2D head_2d = Cam->w2s(head_pos_3d);
        FVector2D foot_2d = Cam->w2s(foot_pos_3d);

        if (head_2d.x < 0.0 || head_2d.y < 0.0 || foot_2d.x < 0.0 || foot_2d.y < 0.0)
            continue;

        float box_h = (float)(foot_2d.y - head_2d.y);
        if (box_h < 4.0f || box_h > Height) continue;

        float box_w = box_h * 0.4f;
        float x = (float)head_2d.x - box_w * 0.5f;
        float y = (float)head_2d.y;

        tmp.push_back({ x, y, box_w, box_h, healths[i] });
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
    while (true)
    {
        // GWorldState key=0 on 13.11 — state[0] IS the UWorld pointer (no encryption)
        // Single read + strip UE tag bit at bit 0
        Cache::Game::UWorld = km::RPM<uintptr_t>(Cache::Core::BaseAdress + Offsets::UWorld);
        Cache::Game::UWorld &= ~1ULL;
        if (!Cache::Game::UWorld) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        Cache::Game::GameInstance = km::RPM<uintptr_t>(Cache::Game::UWorld + Offsets::GameInstance);
        Cache::Game::GameState   = km::RPM<uintptr_t>(Cache::Game::UWorld + Offsets::GameState);

        auto LocalPlayerArray = km::RPM<uintptr_t>(Cache::Game::GameInstance + Offsets::LocalPlayerArray);
        Cache::Game::LocalPlayerArray = km::RPM<uintptr_t>(LocalPlayerArray);
        Cache::Game::PlayerController = km::RPM<uintptr_t>(Cache::Game::LocalPlayerArray + Offsets::PlayerController);
        Cache::Game::APawn            = km::RPM<uintptr_t>(Cache::Game::PlayerController + Offsets::APawn);
        Cache::Game::RootComponent    = km::RPM<uintptr_t>(Cache::Game::APawn + Offsets::RootComponent);
        Cache::Game::RelativeLocation = km::RPM<FVector>(Cache::Game::RootComponent + Offsets::RelativeLocation);
        Cache::Game::CameraManager    = km::RPM<uintptr_t>(Cache::Game::PlayerController + Offsets::CameraManager);

        Cam->GetView();

        Cache::Game::PlayerArray = km::RPM<uintptr_t>(Cache::Game::GameState + Offsets::PlayerStateArray);
        Cache::Game::PlayerCount = km::RPM<int>(Cache::Game::GameState + Offsets::PlayerStateArray + 0x8);

        RenderLoop::Draw();

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
