// Player vault over low cover (sandbag walls ~0.94 m) on the Incheon island.
//
// The island's props carry no parkour markup, so the game's own vault never starts there. This
// mirrors the InfantryAI soldier vault (infantryai.cc "vault over instead of walking round" and
// "Carry vaulting soldiers over the obstacle"):
//  * trigger: rising edge of Space (keyboard, game window focused) or XInput A, while the player is
//    on foot, alive, not in the opening cinematic and moving (measured speed or movement input);
//  * test: ray at +0.45 m forward 1.4 m hits, ray at +1.30 m forward 2.6 m is clear, ground 2.4 m
//    ahead within 0.5 m of the player's height;
//  * carry: TransformNodeComponent::SetWorldTransform each frame along a straight line with a
//    sin arc (peak +0.95 m), facing the direction of travel;
//  * pose: InfantryAIApplyClipToCreature(creature, "vault_over", ...) from the engine pose pass.
//
// Engine functions (GOG CL492282; each prologue checked by Resolve, bytes verified against the GOG
// sdhdship.exe on 2026-12-03; the same RVAs/patterns are used by infantryai.cc / vehlhd.cc):
//   RayCastData::Init                         0x0AC160
//   BasePhysicsSystem::CastRay                0x0A1B00
//   TransformNodeComponent::SetWorldTransform 0x191440
//   SimObject::GetBaseAnimation               0x513DF0 (creature = anim +0x98)
//   SimObject::GetComponentOfType             0x52BE30 / 0x190A60 (CharacterOccupantComponent)
// Data: LocalPlayer 0x235C488, PhysicsSystem 0x216B2C8, TargetingComponent uid 0x2087160.
#include "playervault.hh"
#include "engine.hh"
#include "incheon_intro.hh"
#include "log.hh"
#include <windows.h>
#include <xinput.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace sdmod
{
    // infantryai.cc (being added there; declared here so this file does not depend on the header)
    bool InfantryAIApplyClipToCreature(void* creature, const char* clip, float seconds, float weight);
    float InfantryAIClipDuration(const char* clip);

    namespace
    {
        using namespace eng;

        constexpr float kPi = 3.14159265f;
        constexpr const char* kClip = "vault_over";

        constexpr Func kPvInitRay   = { "RayCastData::Init", 0, 0xAC160, "F3 0F 10 42 08 F3 0F 10 52 04 F3 0F 10 1A" };
        constexpr Func kPvCastRay   = { "BasePhysicsSystem::CastRay", 0, 0xA1B00, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18" };
        constexpr Func kPvSetXform  = { "TransformNodeComponent::SetWorldTransform", 0, 0x191440, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00" };
        constexpr Func kPvGetAnim   = { "SimObject::GetBaseAnimation", 0, 0x513DF0, "48 8B 41 68 48 8B 80 90 00 00 00 48 85 C0 74 24" };
        constexpr Func kPvGetCompA  = { "SimObject::GetComponentOfType (0x52BE30)", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45" };
        constexpr Func kPvGetCompB  = { "SimObject::GetComponentOfType (0x190A60)", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C" };

        constexpr uint32_t kPhysicsSystem = 0x216B2C8;
        constexpr uint32_t kTargetingCompUid = 0x2087160;
        constexpr uint32_t kTargetVehicle = 28;             // eTARGET_TYPE_VEHICLE
        constexpr uint32_t kCharacterOccupantType = 0x96000001;

        struct Api
        {
            void(__fastcall* initRay)(void*, const float*, const float*, int) = nullptr;
            bool(__fastcall* castRay)(void*, void*) = nullptr;
            void(__fastcall* setXform)(void*, const qMatrix44*) = nullptr;
            void*(__fastcall* getAnim)(void*) = nullptr;
            uint8_t*(__fastcall* getCompA)(void*, uint32_t) = nullptr;
            uint8_t*(__fastcall* getCompB)(void*, uint32_t) = nullptr;
            bool resolved = false;
            bool ok = false;
        };
        Api A;

        // State shared with the pose pass (may run on another thread): atomics only.
        std::atomic<void*> gPlayerCreature{ nullptr };
        std::atomic<bool> gVaulting{ false };
        std::atomic<double> gVaultStart{ 0.0 };
        std::atomic<float> gVaultDuration{ 1.f };
        std::atomic<float> gClipDuration{ 0.f };

        // Main-thread-only state
        float gFrom[3]{}, gTo[3]{};
        double gNextAllowed = 0.0;
        double gLastFrame = 0.0;
        bool gPrevButton = false;
        bool gHavePrevPos = false;
        float gPrevPos[3]{};
        float gVel[2]{};
        double gLastMovingAt = -10.0;
        void* gPrevPlayer = nullptr;
        unsigned gVaultCount = 0;

        template<class T> T Rd(const void* p, size_t off)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
        }

        double NowSec()
        {
            static LARGE_INTEGER freq{};
            if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) / static_cast<double>(freq.QuadPart);
        }

        float Clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
        float SmoothStep(float t) { return t * t * (3.f - 2.f * t); }

        bool ResolveApi()
        {
            if (A.resolved) return A.ok;
            A.resolved = true;
            A.initRay = reinterpret_cast<decltype(A.initRay)>(Resolve(kPvInitRay));
            A.castRay = reinterpret_cast<decltype(A.castRay)>(Resolve(kPvCastRay));
            A.setXform = reinterpret_cast<decltype(A.setXform)>(Resolve(kPvSetXform));
            A.getAnim = reinterpret_cast<decltype(A.getAnim)>(Resolve(kPvGetAnim));
            A.getCompA = reinterpret_cast<decltype(A.getCompA)>(Resolve(kPvGetCompA));
            A.getCompB = reinterpret_cast<decltype(A.getCompB)>(Resolve(kPvGetCompB));
            A.ok = A.initRay && A.castRay && A.setXform && A.getAnim && A.getCompB;
            Log("playervault: %s (ray %d/%d xform %d anim %d comp %d/%d)", A.ok ? "ready" : "disabled",
                A.initRay != nullptr, A.castRay != nullptr, A.setXform != nullptr, A.getAnim != nullptr,
                A.getCompA != nullptr, A.getCompB != nullptr);
            return A.ok;
        }

        void* LocalPlayer()
        {
            return *reinterpret_cast<void**>(Base() + kLocalPlayer);
        }

        uint8_t* TransformNode(void* so)
        {
            return so ? Rd<uint8_t*>(so, kSimObjectTransform) : nullptr;
        }

        bool WorldMatrix(void* so, qMatrix44& out)
        {
            uint8_t* tn = TransformNode(so);
            if (!tn) return false;
            out = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            return true;
        }

        // Same test as vehweapon.cc IsLivingSimObject: HealthComponent at [[so+0x68]+0x60], type
        // signature 0xAA...... at +0x18, current health float at +0x54.
        bool Alive(void* so)
        {
            auto* comps = so ? Rd<uint8_t*>(so, 0x68) : nullptr;
            auto* h = comps ? Rd<uint8_t*>(comps, 0x60) : nullptr;
            return h && (Rd<uint32_t>(h, 0x18) & 0xFE000000u) == 0xAA000000u && Rd<float>(h, 0x54) > 0.f;
        }

        // vehlhd.cc VehicleTargetOf: targeting slot eTARGET_TYPE_VEHICLE (set from the start of the
        // enter interaction until the exit completes).
        void* VehicleTarget(void* so)
        {
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            uint8_t* comp = nullptr;
            if (flags & 0xC000) {
                auto* arr = Rd<uint8_t*>(so, 0x68);
                if (arr) comp = Rd<uint8_t*>(arr, 0x140);
            } else if (A.getCompB) {
                const uint32_t uid = *reinterpret_cast<const uint32_t*>(Base() + kTargetingCompUid);
                if (uid != 0xFFFFFFFFu) comp = A.getCompB(so, uid);
            }
            if (!comp) return nullptr;
            auto* vtbl = Rd<void**>(comp, 0);
            if (!vtbl || !vtbl[0x78 / 8]) return nullptr;
            using V_t = uint8_t*(__fastcall*)(void*);
            uint8_t* ts = reinterpret_cast<V_t>(vtbl[0x78 / 8])(comp);
            if (!ts) return nullptr;
            auto* map = Rd<uint8_t*>(ts, 0x60);
            auto* ents = Rd<uint8_t*>(ts, 0x58);
            if (!map || !ents) return nullptr;
            const uint8_t i = map[8 + kTargetVehicle];
            return i ? Rd<void*>(ents, i * 0x38 + 0x28) : nullptr;
        }

        // vehlhd.cc OccupantComponent: CharacterOccupantComponent, vehicle at +0x78 while seated.
        void* OccupiedVehicle(void* so)
        {
            const uint16_t f = Rd<uint16_t>(so, 0x4C);
            uint8_t* occ = nullptr;
            if (f & 0x4000) {
                auto* table = Rd<uint8_t*>(so, 0x68);
                occ = table ? Rd<uint8_t*>(table, 0x2C0) : nullptr;
            } else {
                auto get = (f & 0xF000) && A.getCompA ? A.getCompA : A.getCompB;
                occ = get ? get(so, kCharacterOccupantType) : nullptr;
            }
            return occ ? Rd<void*>(occ, 0x78) : nullptr;
        }

        bool InVehicle(void* so)
        {
            return VehicleTarget(so) != nullptr || OccupiedVehicle(so) != nullptr;
        }

        void* CreatureOf(void* so)
        {
            void* anim = (so && A.getAnim) ? A.getAnim(so) : nullptr;
            return anim ? Rd<void*>(anim, 0x98) : nullptr;
        }

        // infantryai.cc CastRay glue (UFG::RayCastData, 0x120 bytes; hit fraction +0xB4, hit rigid
        // body +0xB8 -> +0x18 -> +0x18 component -> +0x28 SimObject). Hits on `ignore` are dropped.
        bool CastRay(const float from[3], const float to[3], void* ignore, float* fractionOut = nullptr)
        {
            if (!A.initRay || !A.castRay) return false;
            void* physics = *reinterpret_cast<void**>(Base() + kPhysicsSystem);
            if (!physics) return false;
            alignas(16) uint8_t ray[0x120]{};
            *reinterpret_cast<float*>(ray + 0x40) = 1.f;
            for (size_t offset : { 0x44, 0x50, 0x98 })
                *reinterpret_cast<uint32_t*>(ray + offset) = UINT32_MAX;
            A.initRay(ray, from, to, 19);
            if (!A.castRay(physics, ray)) return false;
            if (ignore) {
                void* rigid = Rd<void*>(ray, 0xB8);
                void* data = rigid ? Rd<void*>(rigid, 0x18) : nullptr;
                void* comp = data ? Rd<void*>(data, 0x18) : nullptr;
                void* target = comp ? Rd<void*>(comp, 0x28) : nullptr;
                if (target == ignore) return false;
            }
            if (fractionOut) *fractionOut = Clampf(Rd<float>(ray, 0xB4), 0.f, 1.f);
            return true;
        }

        bool GroundZ(const float at[3], void* ignore, float& outZ)
        {
            const float from[3] = { at[0], at[1], at[2] + 0.9f };
            const float to[3] = { at[0], at[1], at[2] - 4.0f };
            float f = 1.f;
            if (!CastRay(from, to, ignore, &f)) return false;
            outZ = from[2] + (to[2] - from[2]) * f;
            return true;
        }

        // ---- input --------------------------------------------------------------------------
        using XInputGetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
        XInputGetState_t XInputFn()
        {
            static XInputGetState_t fn = nullptr;
            static bool tried = false;
            if (tried) return fn;
            tried = true;
            // the game imports XINPUT9_1_0.dll; use whichever XInput is already loaded first
            for (const char* dll : { "xinput9_1_0.dll", "xinput1_4.dll", "xinput1_3.dll" }) {
                HMODULE m = GetModuleHandleA(dll);
                if (m) { fn = reinterpret_cast<XInputGetState_t>(GetProcAddress(m, "XInputGetState")); if (fn) break; }
            }
            if (!fn) {
                if (HMODULE m = LoadLibraryA("xinput9_1_0.dll"))
                    fn = reinterpret_cast<XInputGetState_t>(GetProcAddress(m, "XInputGetState"));
            }
            return fn;
        }

        bool GameHasFocus()
        {
            HWND w = GetForegroundWindow();
            DWORD pid = 0;
            if (w) GetWindowThreadProcessId(w, &pid);
            return w && pid == GetCurrentProcessId();
        }

        // button: Space or pad A; move: WASD / arrows or left stick past the dead zone
        void ReadInput(bool& button, bool& move)
        {
            button = move = false;
            if (!GameHasFocus()) return;
            button = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
            for (int k : { int('W'), int('A'), int('S'), int('D'), VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT })
                if (GetAsyncKeyState(k) & 0x8000) { move = true; break; }
            if (auto fn = XInputFn()) {
                static ULONGLONG skipUntil[4]{};
                const ULONGLONG tick = GetTickCount64();
                for (DWORD i = 0; i < 4; ++i) {
                    if (tick < skipUntil[i]) continue; // polling a missing pad is slow
                    XINPUT_STATE st{};
                    if (fn(i, &st) != ERROR_SUCCESS) { skipUntil[i] = tick + 2000; continue; }
                    if (st.Gamepad.wButtons & XINPUT_GAMEPAD_A) button = true;
                    const float lx = st.Gamepad.sThumbLX / 32767.f, ly = st.Gamepad.sThumbLY / 32767.f;
                    if (lx * lx + ly * ly > 0.3f * 0.3f) move = true;
                }
            }
        }

        void PlaceAlongVault(void* player, float k)
        {
            qMatrix44 m{};
            uint8_t* tn = TransformNode(player);
            if (!tn || !A.setXform || !WorldMatrix(player, m)) return;
            for (int a = 0; a < 3; ++a) m.m[3][a] = gFrom[a] + (gTo[a] - gFrom[a]) * k;
            m.m[3][2] += sinf(k * kPi) * 0.95f;
            const float dx = gTo[0] - gFrom[0], dy = gTo[1] - gFrom[1];
            const float dl = (std::max)(0.01f, std::hypot(dx, dy));
            m.m[0][0] = dx / dl; m.m[0][1] = dy / dl; m.m[0][2] = 0.f;
            m.m[1][0] = -dy / dl; m.m[1][1] = dx / dl; m.m[1][2] = 0.f;
            m.m[2][0] = 0.f; m.m[2][1] = 0.f; m.m[2][2] = 1.f;
            A.setXform(tn, &m);
        }

        void EndVault(void* player, bool land)
        {
            if (land && player) PlaceAlongVault(player, 1.f);
            gVaulting.store(false, std::memory_order_release);
        }
    }

    void PlayerVaultReset()
    {
        gVaulting.store(false, std::memory_order_release);
        gPlayerCreature.store(nullptr, std::memory_order_release);
        gNextAllowed = 0.0;
        gLastFrame = 0.0;
        gPrevButton = false;
        gHavePrevPos = false;
        gVel[0] = gVel[1] = 0.f;
        gLastMovingAt = -10.0;
        gPrevPlayer = nullptr;
    }

    void PlayerVaultFrame()
    {
        if (!ResolveApi()) return;
        const double now = NowSec();
        const double gap = gLastFrame > 0.0 ? now - gLastFrame : 0.0;
        const float dt = Clampf(static_cast<float>(gap), 0.001f, 0.1f);
        gLastFrame = now;

        void* player = LocalPlayer();
        if (player != gPrevPlayer) {
            // player object swapped (load, respawn): drop everything tied to the old one
            gVaulting.store(false, std::memory_order_release);
            gHavePrevPos = false;
            gPrevPlayer = player;
        }
        gPlayerCreature.store(player ? CreatureOf(player) : nullptr, std::memory_order_release);

        bool button = false, moveInput = false;
        ReadInput(button, moveInput);
        const bool pressed = button && !gPrevButton;
        gPrevButton = button;

        qMatrix44 m{};
        if (!player || !WorldMatrix(player, m)) { gVaulting.store(false); gHavePrevPos = false; return; }
        const float pos[3] = { m.m[3][0], m.m[3][1], m.m[3][2] };
        const bool blocked = !Alive(player) || InVehicle(player) || IncheonIntroActive();

        // ---- vault in progress: carry the player over --------------------------------------
        if (gVaulting.load(std::memory_order_acquire)) {
            if (blocked) { EndVault(player, false); gHavePrevPos = false; return; }
            // a long stall (pause menu, load hitch) shifts the vault instead of skipping it
            if (gap > 0.25) gVaultStart.store(gVaultStart.load() + (gap - dt));
            const float dur = gVaultDuration.load();
            const float t = Clampf(static_cast<float>((now - gVaultStart.load()) / dur), 0.f, 1.f);
            if (t >= 1.f) {
                EndVault(player, true);
                gHavePrevPos = false;
                return;
            }
            // the body crosses during the middle of the clip (same timing as the soldiers)
            PlaceAlongVault(player, SmoothStep(Clampf((t - 0.15f) / 0.6f, 0.f, 1.f)));
            return;
        }

        // ---- horizontal velocity from the position history ---------------------------------
        if (gHavePrevPos && gap < 0.25) {
            const float vx = (pos[0] - gPrevPos[0]) / dt, vy = (pos[1] - gPrevPos[1]) / dt;
            if (std::hypot(vx, vy) < 15.f) { // ignore teleports
                const float a = Clampf(dt * 10.f, 0.f, 1.f);
                gVel[0] += (vx - gVel[0]) * a;
                gVel[1] += (vy - gVel[1]) * a;
            }
        } else {
            gVel[0] = gVel[1] = 0.f;
        }
        memcpy(gPrevPos, pos, sizeof(gPrevPos));
        gHavePrevPos = true;
        const float speed = std::hypot(gVel[0], gVel[1]);
        if (speed > 0.8f) gLastMovingAt = now;

        if (!pressed || blocked || now < gNextAllowed) return;
        // moving toward the obstacle: either still moving, or just stopped against it while the
        // movement input is held (the capsule stops dead at the sandbags)
        if (speed <= 0.8f && !(moveInput && now - gLastMovingAt < 1.0)) return;

        float ux, uy;
        if (speed > 0.8f) { ux = gVel[0] / speed; uy = gVel[1] / speed; }
        else {
            // stopped against the wall: the on-foot player faces where he is pushing
            const float fl = std::hypot(m.m[0][0], m.m[0][1]);
            if (fl < 0.2f) return;
            ux = m.m[0][0] / fl; uy = m.m[0][1] / fl;
        }

        const float clipDur = InfantryAIClipDuration(kClip);
        const float lowA[3] = { pos[0], pos[1], pos[2] + 0.45f };
        const float lowB[3] = { pos[0] + ux * 1.4f, pos[1] + uy * 1.4f, pos[2] + 0.45f };
        const float highA[3] = { pos[0], pos[1], pos[2] + 1.30f };
        const float highB[3] = { pos[0] + ux * 2.6f, pos[1] + uy * 2.6f, pos[2] + 1.30f };
        float land[3] = { pos[0] + ux * 2.4f, pos[1] + uy * 2.4f, pos[2] };
        float landZ = land[2];
        const bool low = CastRay(lowA, lowB, player);
        const bool high = low && CastRay(highA, highB, player);
        const bool ground = low && !high && GroundZ(land, player, landZ) && fabsf(landZ - pos[2]) < 0.5f;
        if (!ground) {
            static unsigned misses;
            if (++misses <= 40)
                Log("playervault: no vault at %.1f %.1f %.1f (low %d high %d ground %d speed %.2f)",
                    pos[0], pos[1], pos[2], low, high, ground, speed);
            return;
        }
        land[2] = landZ;
        memcpy(gFrom, pos, sizeof(gFrom));
        memcpy(gTo, land, sizeof(gTo));
        const float dur = clipDur > 0.f ? Clampf(clipDur, 0.8f, 1.3f) : 1.0f;
        gVaultDuration.store(dur);
        gClipDuration.store(clipDur);
        gVaultStart.store(now);
        gNextAllowed = now + dur + 1.5;
        gVaulting.store(true, std::memory_order_release);
        if (++gVaultCount <= 40)
            Log("playervault: vault #%u from %.2f %.2f %.2f to %.2f %.2f %.2f (%.2f s, clip %.2f s)",
                gVaultCount, pos[0], pos[1], pos[2], land[0], land[1], land[2], dur, clipDur);
    }

    void PlayerVaultApplyPose(void* creature)
    {
        if (!creature || !gVaulting.load(std::memory_order_acquire)) return;
        if (creature != gPlayerCreature.load(std::memory_order_acquire)) return;
        const float clipDur = gClipDuration.load();
        if (clipDur <= 0.f) return;
        const float dur = gVaultDuration.load();
        const float elapsed = static_cast<float>(NowSec() - gVaultStart.load());
        if (elapsed < 0.f || elapsed >= dur) return;
        // play the whole clip across the vault; ease in / out so it hands back to locomotion cleanly
        const float seconds = Clampf(elapsed * (clipDur / dur), 0.f, clipDur);
        const float weight = Clampf((std::min)(elapsed / 0.1f, (dur - elapsed) / 0.15f), 0.f, 1.f);
        if (weight > 0.01f) InfantryAIApplyClipToCreature(creature, kClip, seconds, weight);
    }
}
