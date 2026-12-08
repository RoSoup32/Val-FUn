#include "PlayerLoop.h"
#include "../Math/Math.h"
#include "../Config.h"
#include <chrono>
#include <unordered_map>
#include <cstdio>
#include <cstdarg>
#include <string>
#include <algorithm>
#include <atomic>
#include <cmath>

extern std::atomic<bool> g_esp_active;

std::vector<BoxData> g_boxes_front;
std::vector<BoxData> g_boxes_back;
std::atomic<bool>    g_boxes_dirty{false};
std::mutex           g_boxes_mtx;
std::atomic<int>     g_loop_hz{0};
std::atomic<int>     g_enemy_count{0};
std::atomic<bool>    g_dump_bones{false};

static void PublishBoxes(std::vector<BoxData>&& v)
{
    std::lock_guard<std::mutex> lk(g_boxes_mtx);
    g_boxes_back = std::move(v);
    g_boxes_dirty.store(true);
}

/* ---- skeleton ---------------------------------------------------------------
 *  Bone indices are the common Valorant humanoid rig. UNVERIFIED on this build:
 *  if lines look wrong, dump a pawn's bone array and fix the table.
 */
namespace Bone {
    enum : int { Pelvis = 3, Spine = 4, Chest = 6, Neck = 7, Head = 8,
                 LUpperArm = 11, LForeArm = 12, LHand = 13,
                 RUpperArm = 37, RForeArm = 38, RHand = 39,
                 LThigh = 63, LCalf = 65, LFoot = 66,
                 RThigh = 69, RCalf = 71, RFoot = 72 };
}
static const int kBones[] = {
    Bone::Pelvis, Bone::Spine, Bone::Chest, Bone::Neck, Bone::Head,
    Bone::LUpperArm, Bone::LForeArm, Bone::LHand,
    Bone::RUpperArm, Bone::RForeArm, Bone::RHand,
    Bone::LThigh, Bone::LCalf, Bone::LFoot,
    Bone::RThigh, Bone::RCalf, Bone::RFoot };
static constexpr int kNumBones = (int)(sizeof(kBones) / sizeof(kBones[0]));
static const int kLinks[][2] = {
    {Bone::Head, Bone::Neck}, {Bone::Neck, Bone::Chest}, {Bone::Chest, Bone::Spine}, {Bone::Spine, Bone::Pelvis},
    {Bone::Neck, Bone::LUpperArm}, {Bone::LUpperArm, Bone::LForeArm}, {Bone::LForeArm, Bone::LHand},
    {Bone::Neck, Bone::RUpperArm}, {Bone::RUpperArm, Bone::RForeArm}, {Bone::RForeArm, Bone::RHand},
    {Bone::Pelvis, Bone::LThigh}, {Bone::LThigh, Bone::LCalf}, {Bone::LCalf, Bone::LFoot},
    {Bone::Pelvis, Bone::RThigh}, {Bone::RThigh, Bone::RCalf}, {Bone::RCalf, Bone::RFoot} };

/* component-space bone: FTransform3f, 0x30 stride (quat4f, vec3f+pad, scale3f+pad) */
struct BoneTransform { float qx, qy, qz, qw; float tx, ty, tz, p0; float sx, sy, sz, p1; };
static constexpr size_t kBoneStride = sizeof(BoneTransform);
static_assert(sizeof(BoneTransform) == 0x30, "bone stride");

/* ComponentToWorld: FTransform with doubles (UE5 LWC) */
struct CompToWorld { double qx, qy, qz, qw; double tx, ty, tz, p0; double sx, sy, sz, p1; };

static bool Finite(double v) { return std::isfinite(v) && std::fabs(v) < 1.0e7; }

static FVector BoneWorld(const CompToWorld& c, const BoneTransform& b)
{
    /* scale, rotate by component quat, translate */
    double vx = b.tx * c.sx, vy = b.ty * c.sy, vz = b.tz * c.sz;
    double tx = 2.0 * (c.qy * vz - c.qz * vy);
    double ty = 2.0 * (c.qz * vx - c.qx * vz);
    double tz = 2.0 * (c.qx * vy - c.qy * vx);
    return FVector(vx + c.qw * tx + (c.qy * tz - c.qz * ty) + c.tx,
                   vy + c.qw * ty + (c.qz * tx - c.qx * tz) + c.ty,
                   vz + c.qw * tz + (c.qx * ty - c.qy * tx) + c.tz);
}

struct PlayerRead {
    uintptr_t player_state = 0, spawned = 0, pawn_private = 0, pawn = 0;
    uintptr_t damage_handler = 0, root = 0, mesh = 0;
    uint8_t   was_ally = 0;
    float     health = 0.f;
    FVector   pos;
    CompToWorld ctw{};
    uintptr_t bone_arr = 0, bone_cache = 0;
    int32_t   bone_count = 0;
    float     last_render = 0.f;
    BoneTransform bones[kNumBones]{};
    bool      bones_ok[kNumBones]{};
};

/*
 *  Visibility from the mesh's LastRenderTime. We don't need the world clock: the
 *  engine only advances this value while the mesh is actually being rendered, so
 *  a player is "visible" while it keeps changing between our reads and "hidden"
 *  once it has been frozen for longer than the grace window. (Occlusion culling
 *  is what freezes it behind walls — this is render-activity, not a ray test.)
 */
struct VisState { float last = 0.f; std::chrono::steady_clock::time_point changed{}; bool seen = false; };
static std::unordered_map<uintptr_t, VisState> s_vis;

static bool UpdateVisible(uintptr_t pawn, float lrt, double grace_ms, std::chrono::steady_clock::time_point now)
{
    if (!std::isfinite(lrt) || lrt <= 0.f) return false;
    auto& v = s_vis[pawn];
    if (!v.seen) { v.seen = true; v.last = lrt; v.changed = now - std::chrono::hours(1); return false; }
    if (lrt != v.last) { v.last = lrt; v.changed = now; }
    return std::chrono::duration<double, std::milli>(now - v.changed).count() < grace_ms;
}


/* ---- diagnostics (read-only) ------------------------------------------------ */
struct Diag {
    int states = 0, pawns = 0, meshes = 0, bones_ready = 0, ctw_ok = 0, built = 0, skel = 0, vis = 0;
    int player_count = 0;
};
static Diag s_diag;

static std::string ExeDir()
{
    char buf[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string p(buf);
    size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? std::string() : p.substr(0, s + 1);
}

static void LogLine(const char* fmt, ...)
{
    static FILE* f = nullptr;
    if (!f) fopen_s(&f, (ExeDir() + "esp.log").c_str(), "w");
    if (!f) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
}

/*
 *  F4: dump one enemy's whole bone array so the bone indices can be fitted from real
 *  data. For every bone: component-space position, world position, screen position,
 *  and the world height above the mesh origin (the head is the top of the skeleton).
 */
static void DumpBones(const std::vector<PlayerRead>& P)
{
    const PlayerRead* pick = nullptr;
    for (auto& p : P)
        if (p.pawn && p.pawn != Cache::Game::APawn && p.mesh && p.bone_arr &&
            p.bone_count >= 10 && p.bone_count <= 512 && p.health > 0.f)
        { if (!pick || (pick->was_ally && !p.was_ally)) pick = &p; }
    if (!pick) { LogLine("[dump] no readable player to dump"); return; }

    std::vector<BoneTransform> all((size_t)pick->bone_count);
    km::ReadRaw(pick->bone_arr, all.data(), all.size() * kBoneStride);

    FILE* f = nullptr;
    fopen_s(&f, (ExeDir() + "bones_dump.txt").c_str(), "w");
    if (!f) return;
    fprintf(f, "pawn=0x%llx mesh=0x%llx bone_arr=0x%llx count=%d ally=%d health=%.0f\n",
            (unsigned long long)pick->pawn, (unsigned long long)pick->mesh,
            (unsigned long long)pick->bone_arr, pick->bone_count, (int)pick->was_ally, pick->health);
    fprintf(f, "ctw q=(%.4f %.4f %.4f %.4f) t=(%.1f %.1f %.1f) s=(%.3f %.3f %.3f)\n",
            pick->ctw.qx, pick->ctw.qy, pick->ctw.qz, pick->ctw.qw,
            pick->ctw.tx, pick->ctw.ty, pick->ctw.tz, pick->ctw.sx, pick->ctw.sy, pick->ctw.sz);
    fprintf(f, "idx | comp x y z | world x y z | screen x y | height\n");
    for (int i = 0; i < pick->bone_count; i++) {
        const BoneTransform& b = all[i];
        FVector w = BoneWorld(pick->ctw, b);
        FVector2D s = Cam->w2s(w);
        fprintf(f, "%3d | %9.2f %9.2f %9.2f | %11.1f %11.1f %11.1f | %7.0f %7.0f | %7.1f\n",
                i, b.tx, b.ty, b.tz, w.x, w.y, w.z, s.x, s.y, w.z - pick->ctw.tz);
    }
    fprintf(f, "\nconfigured indices:");
    for (int i = 0; i < kNumBones; i++) fprintf(f, " %d", kBones[i]);
    fprintf(f, "\n");
    fclose(f);
    LogLine("[dump] wrote bones_dump.txt (%d bones)", pick->bone_count);
}

/*
 *  Turns the raw per-player reads into screen-space boxes. Pure (no DMA), so a
 *  test harness can feed it fake reads.
 */
static std::vector<BoxData> BuildBoxes(std::vector<PlayerRead>& P)
{
    const int count = (int)P.size();
    const Config cfg = g_cfg;           /* one consistent snapshot per frame */
    const auto vis_now = std::chrono::steady_clock::now();

    /* drop tracker entries for pawns that are gone */
    if (s_vis.size() > 128) s_vis.clear();
    for (auto it = s_vis.begin(); it != s_vis.end(); ) {
        bool alive = false;
        for (auto& q : P) if (q.pawn == it->first) { alive = true; break; }
        it = alive ? std::next(it) : s_vis.erase(it);
    }
    std::vector<BoxData> out;
    out.reserve(count);

    for (auto& p : P)
    {
        if (!p.pawn || p.pawn == Cache::Game::APawn) continue;
        const bool ally = p.was_ally != 0;
        if (ally && !cfg.showAllies) continue;
        if (!(p.health > 0.f && p.health <= 200.f)) continue;
        if (!Finite(p.pos.x) || !Finite(p.pos.y) || !Finite(p.pos.z)) continue;
        if (p.pos.x == 0.0 && p.pos.y == 0.0 && p.pos.z == 0.0) continue;

        const double dist_m = (p.pos - Cache::View::view.Location).Length() / 100.0;
        if (cfg.maxDist < 499.f && dist_m > cfg.maxDist) continue;

        const bool visible = UpdateVisible(p.pawn, p.last_render, cfg.visGraceMs, vis_now);
        if (cfg.onlyVisible && !ally && !visible) continue;

        BoxData box{};
        box.health = p.health;
        box.visible = visible;
        box.dist   = (float)dist_m;
        box.ally   = ally;

        /* world-space bones -> screen */
        FVector2D s2[kNumBones];
        bool      ok[kNumBones] = {};
        const bool ctw_ok = Finite(p.ctw.tx) && Finite(p.ctw.ty) && Finite(p.ctw.tz) &&
                            std::fabs(p.ctw.qx * p.ctw.qx + p.ctw.qy * p.ctw.qy +
                                      p.ctw.qz * p.ctw.qz + p.ctw.qw * p.ctw.qw - 1.0) < 0.05 &&
                            p.ctw.sx > 0.01 && p.ctw.sx < 100.0;
        if (ctw_ok && p.bone_arr)
        {
            for (int b = 0; b < kNumBones; b++) {
                const BoneTransform& bt = p.bones[b];
                if (kBones[b] >= p.bone_count) continue;
                if (!std::isfinite(bt.tx) || !std::isfinite(bt.ty) || !std::isfinite(bt.tz)) continue;
                if (bt.tx == 0.f && bt.ty == 0.f && bt.tz == 0.f) continue;
                FVector w = BoneWorld(p.ctw, bt);
                FVector2D s = Cam->w2s(w);
                if (s.x < 0.0 && s.y < 0.0) continue;   /* behind camera sentinel */
                s2[b] = s; ok[b] = true;
            }
        }

        auto idx = [](int bone) { for (int i = 0; i < kNumBones; i++) if (kBones[i] == bone) return i; return -1; };

        int okc = 0;
        for (int b = 0; b < kNumBones; b++) okc += ok[b];

        if (okc >= 8 && ok[idx(Bone::Head)])
        {
            /* box from the projected skeleton, padded; head gets extra headroom */
            float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
            for (int b = 0; b < kNumBones; b++) if (ok[b]) {
                minx = std::min(minx, (float)s2[b].x); maxx = std::max(maxx, (float)s2[b].x);
                miny = std::min(miny, (float)s2[b].y); maxy = std::max(maxy, (float)s2[b].y);
            }
            float hgt = maxy - miny;
            if (hgt < 4.f || hgt > Height * 1.5f) continue;
            float padY = hgt * 0.08f, padX = std::max(hgt * 0.06f, 3.f);
            box.x = minx - padX; box.y = miny - padY * 1.6f;
            box.w = (maxx - minx) + padX * 2.f; box.h = hgt + padY * 2.6f;

            for (auto& l : kLinks) {
                int a = idx(l[0]), c = idx(l[1]);
                if (a < 0 || c < 0 || !ok[a] || !ok[c]) continue;
                box.bones.push_back({ (float)s2[a].x, (float)s2[a].y, (float)s2[c].x, (float)s2[c].y });
            }
            box.has_skeleton = !box.bones.empty();
            int hi = idx(Bone::Head);
            box.has_head = true; box.hx = (float)s2[hi].x; box.hy = (float)s2[hi].y;
        }
        else
        {
            if (cfg.needSkeleton) continue;
            /* skeleton unreadable -> fall back to the root-based box */
            FVector2D head_2d = Cam->w2s(FVector(p.pos.x, p.pos.y, p.pos.z + 90.0));
            FVector2D foot_2d = Cam->w2s(FVector(p.pos.x, p.pos.y, p.pos.z - 100.0));
            if (head_2d.x < 0.0 || head_2d.y < 0.0 || foot_2d.x < 0.0 || foot_2d.y < 0.0) continue;
            float bh = (float)(foot_2d.y - head_2d.y);
            if (bh < 4.f || bh > Height) continue;
            box.w = bh * 0.4f; box.h = bh;
            box.x = (float)head_2d.x - box.w * 0.5f; box.y = (float)head_2d.y;
        }
        out.push_back(std::move(box));
    }

    s_diag.built = (int)out.size();
    s_diag.skel = 0; s_diag.vis = 0;
    for (auto& b : out) { s_diag.skel += b.has_skeleton; s_diag.vis += (b.visible && !b.ally); }
    return out;
}

/*
 *  RenderLoop::Draw — scatter reads, one batch per pointer-chain level.
 */
void RenderLoop::Draw()
{
    if (!g_esp_active.load())
        return;
    if (!Cache::Game::UWorld || !Cache::Game::GameState || !Cache::Game::APawn ||
        !Cache::Game::PlayerArray || Cache::Game::PlayerCount <= 0 || Cache::Game::PlayerCount > 64)
    {
        g_enemy_count.store(0);
        PublishBoxes({});
        return;
    }

    const int count = Cache::Game::PlayerCount;
    auto scatter = km::CreateScatterHandle();
    if (!scatter)
        return;

    std::vector<PlayerRead> P(count);

    /* 1: player-state pointers */
    for (int i = 0; i < count; i++)
        km::AddScatterRead(scatter, Cache::Game::PlayerArray + i * sizeof(uintptr_t), &P[i].player_state);
    km::ExecuteScatterRead(scatter);

    /* 2: pawn pointers */
    for (auto& p : P) {
        if (!p.player_state) continue;
        km::AddScatterRead(scatter, p.player_state + Offsets::SpawnedCharacter, &p.spawned);
        km::AddScatterRead(scatter, p.player_state + Offsets::PawnPrivate, &p.pawn_private);
    }
    km::ExecuteScatterRead(scatter);
    for (auto& p : P) p.pawn = p.spawned ? p.spawned : p.pawn_private;

    /* 3: components off the pawn */
    for (auto& p : P) {
        if (!p.pawn || p.pawn == Cache::Game::APawn) continue;
        km::AddScatterRead(scatter, p.pawn + Offsets::DamageHandler, &p.damage_handler);
        km::AddScatterRead(scatter, p.pawn + Offsets::RootComponent, &p.root);
        km::AddScatterRead(scatter, p.pawn + Offsets::Mesh, &p.mesh);
        km::AddScatterRead(scatter, p.pawn + Offsets::WasAlly, &p.was_ally);
    }
    km::ExecuteScatterRead(scatter);

    /* 4: health, root position, mesh transform + bone array headers */
    for (auto& p : P) {
        if (p.damage_handler) km::AddScatterRead(scatter, p.damage_handler + Offsets::Health, &p.health);
        if (p.root)           km::AddScatterRead(scatter, p.root + Offsets::RelativeLocation, &p.pos);
        if (p.mesh) {
            km::AddScatterRead(scatter, p.mesh + Offsets::ComponentToWorld, &p.ctw);
            km::AddScatterRead(scatter, p.mesh + Offsets::BoneArray, &p.bone_arr);
            km::AddScatterRead(scatter, p.mesh + Offsets::BoneArrayCache, &p.bone_cache);
            km::AddScatterRead(scatter, p.mesh + Offsets::BoneCount, &p.bone_count);
            km::AddScatterRead(scatter, p.mesh + Offsets::LastRenderTime, &p.last_render);
        }
    }
    km::ExecuteScatterRead(scatter);

    /* 5: the bones we need (pick whichever of the two arrays is live) */
    for (auto& p : P) {
        if (!p.mesh) continue;
        uintptr_t arr = p.bone_arr ? p.bone_arr : p.bone_cache;
        if (!arr || p.bone_count < 10 || p.bone_count > 512) continue;
        p.bone_arr = arr;
        for (int b = 0; b < kNumBones; b++)
            if (kBones[b] < p.bone_count)
                km::AddScatterRead(scatter, arr + (uintptr_t)kBones[b] * kBoneStride, &p.bones[b]);
    }
    km::ExecuteScatterRead(scatter);
    km::CloseScatterHandle(scatter);

    s_diag = Diag{};
    s_diag.player_count = count;
    for (auto& p : P) {
        s_diag.states += p.player_state != 0;
        s_diag.pawns  += (p.pawn != 0 && p.pawn != Cache::Game::APawn);
        s_diag.meshes += p.mesh != 0;
        s_diag.bones_ready += (p.bone_arr != 0 && p.bone_count >= 10 && p.bone_count <= 512);
        s_diag.ctw_ok += (Finite(p.ctw.tx) && Finite(p.ctw.ty) && Finite(p.ctw.tz) && p.ctw.sx > 0.01);
    }
    if (g_dump_bones.exchange(false)) DumpBones(P);

    std::vector<BoxData> out = BuildBoxes(P);

    int enemies = 0;
    for (auto& b : out) if (!b.ally) ++enemies;
    g_enemy_count.store(enemies);
    PublishBoxes(std::move(out));
}

/*
 *  Loop::Start — walks the UE pointer chain every tick. Every hop is
 *  null-checked so a lost link never feeds garbage into the draw pass.
 */
void Loop::Start()
{
    auto reset = []() {
        Cache::Game::UWorld = Cache::Game::GameState = Cache::Game::APawn = 0;
        Cache::Game::PlayerArray = 0; Cache::Game::PlayerCount = 0;
        g_enemy_count.store(0);
        PublishBoxes({});
    };
    auto hz_t0 = std::chrono::steady_clock::now();
    int  hz_n  = 0;

    while (true)
    {
        auto gw = km::RPM<uintptr_t>(Cache::Core::BaseAdress + Offsets::UWorld);
        Cache::Game::UWorld = gw ? km::RPM<uintptr_t>(gw) : 0;
        if (!Cache::Game::UWorld) { reset(); std::this_thread::sleep_for(std::chrono::milliseconds(500)); continue; }

        Cache::Game::GameInstance = km::RPM<uintptr_t>(Cache::Game::UWorld + Offsets::GameInstance);
        Cache::Game::GameState    = km::RPM<uintptr_t>(Cache::Game::UWorld + Offsets::GameState);
        if (!Cache::Game::GameInstance || !Cache::Game::GameState) { reset(); std::this_thread::sleep_for(std::chrono::milliseconds(250)); continue; }

        auto lpa = km::RPM<uintptr_t>(Cache::Game::GameInstance + Offsets::LocalPlayerArray);
        Cache::Game::LocalPlayerArray = lpa ? km::RPM<uintptr_t>(lpa) : 0;
        Cache::Game::PlayerController = Cache::Game::LocalPlayerArray ? km::RPM<uintptr_t>(Cache::Game::LocalPlayerArray + Offsets::PlayerController) : 0;
        if (!Cache::Game::PlayerController) { reset(); std::this_thread::sleep_for(std::chrono::milliseconds(250)); continue; }

        Cache::Game::APawn         = km::RPM<uintptr_t>(Cache::Game::PlayerController + Offsets::APawn);
        Cache::Game::CameraManager = km::RPM<uintptr_t>(Cache::Game::PlayerController + Offsets::CameraManager);
        if (!Cache::Game::CameraManager) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }

        Cache::Game::RootComponent = Cache::Game::APawn ? km::RPM<uintptr_t>(Cache::Game::APawn + Offsets::RootComponent) : 0;
        if (Cache::Game::RootComponent)
            Cache::Game::RelativeLocation = km::RPM<FVector>(Cache::Game::RootComponent + Offsets::RelativeLocation);

        Cam->GetView();

        Cache::Game::PlayerArray = km::RPM<uintptr_t>(Cache::Game::GameState + Offsets::PlayerStateArray);
        Cache::Game::PlayerCount = km::RPM<int>(Cache::Game::GameState + Offsets::PlayerStateArray + 0x8);

        RenderLoop::Draw();

        ++hz_n;
        auto now = std::chrono::steady_clock::now();
        if (now - hz_t0 >= std::chrono::seconds(1)) { g_loop_hz.store(hz_n); hz_n = 0; hz_t0 = now; }
        static auto log_t0 = now;
        if (now - log_t0 >= std::chrono::seconds(2)) {
            log_t0 = now;
            LogLine("hz=%d players=%d states=%d pawns=%d meshes=%d bones_ready=%d ctw_ok=%d built=%d skeleton=%d visible=%d "
                    "uworld=%llx gs=%llx pc=%llx lp=%llx cam=%llx fov=%.1f",
                    g_loop_hz.load(), s_diag.player_count, s_diag.states, s_diag.pawns, s_diag.meshes, s_diag.bones_ready,
                    s_diag.ctw_ok, s_diag.built, s_diag.skel, s_diag.vis,
                    (unsigned long long)Cache::Game::UWorld, (unsigned long long)Cache::Game::GameState,
                    (unsigned long long)Cache::Game::PlayerController, (unsigned long long)Cache::Game::APawn,
                    (unsigned long long)Cache::Game::CameraManager, Cache::View::view.FOV);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds((int)g_cfg.updateMs));
    }
}
