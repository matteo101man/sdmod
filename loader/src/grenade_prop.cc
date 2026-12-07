// Visible thrown-grenade prop for InfantryAI (see grenade_prop.hh).
//
// Spawn path = the DShK emplacement's (infantryai.cc QueueEmplacementSpawn / ServicePendingSpawns):
// FindPropertySet -> ObjectResourceManager::PreLoadCriticalResource / IsLoaded ->
// SpawnInfoInterface::SpawnObject(name, set, xform). Unlike the DShK we keep one ORM reference on
// the set for the whole session (taken in GrenadePropFrame, dropped in GrenadePropClear), so a
// throw never waits for streaming: if the model is not resident yet the launch returns -1.
//
// Motion: every rigid body of the prop is made keyframed (0x100) and non-colliding (layer 21),
// then each frame the transform node gets the new world matrix (SetWorldTransform +
// UpdateWorldTransform) and inflated bodies follow (RigidBody::SetTransform), the same sequence as
// tcguard.cc AnchorIncheonProp / SyncIncheonBodyTransform. Props are looked up by uid every frame,
// never by cached pointer.
#include "grenade_prop.hh"
#include "engine.hh"
#include "log.hh"
#include <windows.h>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace sdmod
{
    uint32_t Hash32(const char* s); // content.cc (qStringHash32)

    namespace
    {
        using namespace eng;

        constexpr const char* kGrenadeSet = "object-physical-prop-StreamedObject-SDMOD_M67Grenade";
        constexpr int kMaxGrenades = 16;
        constexpr float kPi = 3.14159265f;

        // GOG CL492282 addresses, identical to the copies in infantryai.cc / tcguard.cc.
        constexpr Func kOrmInstance  = { "ObjectResourceManager::Instance", 0, 0x43F270, "48 8B 05 71 23 FC 01 C3" };
        constexpr Func kPreLoad      = { "ObjectResourceManager::PreLoadCriticalResource", 0, 0x43FDF0, "40 53 48 81 EC 40 01 00 00 48 8B D9 41 B8" };
        constexpr Func kIsLoaded     = { "ObjectResourceManager::IsLoaded", 0, 0x43F460, "48 83 EC 28 48 8B 0D 75 21 FC 01 45 33 C0" };
        constexpr Func kRelease      = { "ObjectResourceManager::ReleaseCriticalResource", 0, 0x441B20, "40 53 48 83 EC 20 48 8B D9 48 8B 0D B0 FA" };
        constexpr Func kGetComp      = { "SimObject::GetComponentOfType", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33" };
        constexpr Func kGetCompNext  = { "SimObject::GetComponentOfTypeNext", 0, 0x190AC0, "48 89 5C 24 08 8B 59 60 45 8B D0 44 8B DA" };
        constexpr Func kFindSimObj   = { "SimObjectManager::Find", 0, 0x190BD0, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9" };
        constexpr Func kQueueDelete  = { "SimObject::QueueDelete", 0, 0x190550, "48 8B D1 48 8D 0D 46 BE 1C 02 E9" };
        constexpr Func kSetMotion    = { "RigidBody::SetMotionType", 0, 0xB15A0, "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF" };
        constexpr Func kSetLayer     = { "RigidBody::SetCollisionLayer", 0, 0xB0710, "48 8B 81 A8 00 00 00 45 33 D2 41 83 F8 FF" };
        constexpr Func kNodeXform    = { "TransformNodeComponent::SetWorldTransform", 0, 0x191440, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00" };
        constexpr Func kNodeUpdate   = { "TransformNodeComponent::UpdateWorldTransform", 0, 0x191CF0, "48 89 74 24 18 48 89 7C 24 20 55 48 8D AC 24 60" };
        constexpr Func kBodyXform    = { "RigidBody::SetTransform", 0, 0xB26D0, "40 53 48 83 EC 60 48 8B D9 48 8D 4C 24 20" };

        constexpr uint32_t kSimObjectManager = 0x235C3A0;
        constexpr uint32_t kRigidBodyTypeUid = 0x208165C; // u32 filled at runtime (addr/WEAPON_PHYSICS.md)
        constexpr uint32_t kMotionKeyframed  = 0x100;
        constexpr uint32_t kLayerNoCollision = 21;

        struct Api
        {
            void*(__fastcall* ormInstance)() = nullptr;
            void(__fastcall* preload)(void*, void*) = nullptr;
            bool(__fastcall* isLoaded)(void*, void*) = nullptr;
            void(__fastcall* release)(void*, void*) = nullptr;
            void*(__fastcall* findSet)(const qSymbol&) = nullptr;
            void*(__fastcall* spawnXform)(const qSymbol&, void*, const qMatrix44&, int, void*, void*) = nullptr;
            uint8_t*(__fastcall* getComp)(void*, uint32_t) = nullptr;
            uint8_t*(__fastcall* getCompNext)(void*, uint32_t, uint32_t, uint8_t*) = nullptr;
            void*(__fastcall* findSimObj)(void*, uint32_t) = nullptr;
            void(__fastcall* queueDelete)(void*) = nullptr;
            void(__fastcall* setMotion)(uint8_t*, uint32_t) = nullptr;
            void(__fastcall* setLayer)(uint8_t*, uint32_t, int, int, int) = nullptr;
            void(__fastcall* nodeXform)(void*, const qMatrix44*) = nullptr;
            void(__fastcall* nodeUpdate)(void*) = nullptr;
            void(__fastcall* bodyXform)(void*, const qMatrix44*) = nullptr;
            bool resolved = false;
            bool ok = false; // everything needed to spawn, move and delete
        };
        Api A;

        struct Grenade
        {
            bool used = false;
            bool spawned = false;   // false: queued by Launch, spawned by the next Frame
            int handle = -1;
            uint32_t uid = 0;       // SimObject name uid
            float from[3]{}, to[3]{};
            float flight = 1.f, rest = 0.f;
            float gravity = 9.81f, vz0 = 0.f;
            float heading = 0.f, spinRate = 10.f, spinPhase = 0.f;
            double t0 = 0.0;
        };

        SRWLOCK gLock = SRWLOCK_INIT;
        Grenade gSlots[kMaxGrenades];
        void* gSet = nullptr;        // PropertySet (owned by the engine)
        bool gHeld = false;          // we hold one ORM reference on gSet
        bool gReady = false;         // gSet resident: launches accepted
        int gNextHandle = 0;
        unsigned gSpawnSeq = 1;
        unsigned gFrame = 0;
        bool gLoggedMissing = false;

        template<class T> void Bind(T& fn, const Func& f) { fn = reinterpret_cast<T>(Resolve(f)); }

        void ResolveApi()
        {
            if (A.resolved) return;
            A.resolved = true;
            Bind(A.ormInstance, kOrmInstance);
            Bind(A.preload, kPreLoad);
            Bind(A.isLoaded, kIsLoaded);
            Bind(A.release, kRelease);
            Bind(A.findSet, FindPropertySet);
            Bind(A.spawnXform, SpawnObjectSetXform);
            Bind(A.getComp, kGetComp);
            Bind(A.getCompNext, kGetCompNext);
            Bind(A.findSimObj, kFindSimObj);
            Bind(A.queueDelete, kQueueDelete);
            Bind(A.setMotion, kSetMotion);
            Bind(A.setLayer, kSetLayer);
            Bind(A.nodeXform, kNodeXform);
            Bind(A.nodeUpdate, kNodeUpdate);
            Bind(A.bodyXform, kBodyXform);
            A.ok = A.ormInstance && A.preload && A.isLoaded && A.release && A.findSet && A.spawnXform &&
                   A.findSimObj && A.queueDelete && A.nodeXform;
            Log("grenade_prop: engine functions %s", A.ok ? "resolved" : "MISSING (grenade props disabled)");
        }

        void* FindObj(uint32_t uid)
        {
            if (!uid || !A.findSimObj) return nullptr;
            return A.findSimObj(reinterpret_cast<void*>(Base() + kSimObjectManager), uid);
        }

        uint32_t RigidBodyType()
        {
            return *reinterpret_cast<const uint32_t*>(Base() + kRigidBodyTypeUid);
        }

        // Keyframed + no collision, so the engine neither simulates the prop nor lets it push anyone.
        // Re-checked every frame because the body may inflate after the spawn.
        void PinBodies(void* so)
        {
            if (!A.getComp || !A.setMotion) return;
            const uint32_t type = RigidBodyType();
            if (type == UINT32_MAX) return;
            uint8_t* rb = A.getComp(so, type);
            for (int i = 0; rb && i < 4; ++i, rb = A.getCompNext ? A.getCompNext(so, type, 0, rb) : nullptr) {
                const uint32_t motion = *reinterpret_cast<const uint32_t*>(rb + 0x108) & 0x3C0u;
                if (motion == kMotionKeyframed) continue;
                A.setMotion(rb, kMotionKeyframed);
                if (A.setLayer) A.setLayer(rb, kLayerNoCollision, -1, -1, -1);
            }
        }

        void MoveObj(void* so, const qMatrix44& m)
        {
            auto* node = *reinterpret_cast<void**>(static_cast<uint8_t*>(so) + kSimObjectTransform);
            if (!node) return;
            alignas(16) qMatrix44 world = m;
            A.nodeXform(node, &world);
            if (A.nodeUpdate) A.nodeUpdate(node);
            if (!A.getComp || !A.bodyXform) return;
            const uint32_t type = RigidBodyType();
            if (type == UINT32_MAX) return;
            uint8_t* rb = A.getComp(so, type);
            for (int i = 0; rb && i < 4; ++i, rb = A.getCompNext ? A.getCompNext(so, type, 0, rb) : nullptr)
                if (*reinterpret_cast<void**>(rb + 0xA8)) A.bodyXform(rb, &world);
        }

        // World matrix of grenade g at time t since release (rows: x, y, z axes, position).
        qMatrix44 Pose(const Grenade& g, float t)
        {
            float p[3], tumble;
            if (t < g.flight) {
                const float s = t / g.flight;
                p[0] = g.from[0] + (g.to[0] - g.from[0]) * s;
                p[1] = g.from[1] + (g.to[1] - g.from[1]) * s;
                p[2] = g.from[2] + g.vz0 * t - 0.5f * g.gravity * t * t;
                tumble = g.spinPhase + g.spinRate * t;
            } else {
                // landed: lying on its side at the landing point (body radius ~2.6 cm)
                p[0] = g.to[0]; p[1] = g.to[1]; p[2] = g.to[2] + 0.03f;
                tumble = 0.5f * kPi;
            }
            const float ch = cosf(g.heading), sh = sinf(g.heading);
            const float ca = cosf(tumble), sa = sinf(tumble);
            const float f[3] = { ch, sh, 0.f };   // travel direction
            const float r[3] = { -sh, ch, 0.f };  // tumble axis (left)
            const float u[3] = { 0.f, 0.f, 1.f };
            qMatrix44 m{};
            for (int i = 0; i < 3; ++i) {
                m.m[0][i] = f[i] * ca - u[i] * sa;
                m.m[1][i] = r[i];
                m.m[2][i] = u[i] * ca + f[i] * sa;
                m.m[3][i] = p[i];
            }
            m.m[3][3] = 1.f;
            return m;
        }

        void DeleteSlot(Grenade& g)
        {
            if (g.spawned && A.queueDelete)
                if (void* so = FindObj(g.uid)) A.queueDelete(so);
            g = Grenade{};
        }

        // Take (once) and poll the session reference on the grenade set.
        void UpdateModel()
        {
            if (!A.ok) { gReady = false; return; }
            void* orm = A.ormInstance();
            if (!orm) { gReady = false; return; }
            if (!gSet) {
                if ((gFrame % 60) != 1) return; // the set appears when the mod XML is loaded; poll ~1/s
                gSet = A.findSet(qSymbol{ Hash32(kGrenadeSet) });
                if (!gSet) {
                    if (!gLoggedMissing) {
                        gLoggedMissing = true;
                        Log("grenade_prop: PropertySet %s not found (infantryai grenade.xml not loaded?)", kGrenadeSet);
                    }
                    return;
                }
            }
            if (!gHeld) {
                A.preload(orm, gSet);
                gHeld = true;
            }
            const bool ready = A.isLoaded(orm, gSet);
            if (ready && !gReady) Log("grenade_prop: M67 grenade model resident");
            gReady = ready;
        }
    }

    int GrenadePropLaunch(const float from[3], const float to[3], float flightSeconds, float restSeconds)
    {
        if (!from || !to) return -1;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(from[i]) || !std::isfinite(to[i])) return -1;
        AcquireSRWLockExclusive(&gLock);
        int handle = -1;
        if (A.ok && gReady) {
            for (auto& g : gSlots) {
                if (g.used) continue;
                g = Grenade{};
                g.used = true;
                g.handle = handle = gNextHandle;
                gNextHandle = (gNextHandle + 1) & 0x3FFFFFFF;
                for (int i = 0; i < 3; ++i) { g.from[i] = from[i]; g.to[i] = to[i]; }
                const float T = (std::isfinite(flightSeconds) ? flightSeconds : 1.f);
                g.flight = T < 0.15f ? 0.15f : (T > 6.f ? 6.f : T);
                g.rest = (std::isfinite(restSeconds) && restSeconds > 0.f) ? (restSeconds > 10.f ? 10.f : restSeconds) : 0.f;
                const float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
                const float horiz = sqrtf(dx * dx + dy * dy);
                // Real gravity, but keep the apex (above the from->to chord) under ~35% of the
                // distance so long slow flights do not become mortar lobs.
                const float apexCap = horiz * 0.35f > 1.f ? horiz * 0.35f : 1.f;
                const float gCap = 8.f * apexCap / (g.flight * g.flight);
                g.gravity = gCap < 9.81f ? gCap : 9.81f;
                g.vz0 = (dz + 0.5f * g.gravity * g.flight * g.flight) / g.flight;
                g.heading = horiz > 0.01f ? atan2f(dy, dx) : 0.f;
                const unsigned r = static_cast<unsigned>(handle) * 2654435761u;
                g.spinRate = 2.f * kPi * (1.3f + 0.7f * static_cast<float>((r >> 8) & 0xFF) / 255.f); // 1.3-2.0 rev/s
                g.spinPhase = 2.f * kPi * static_cast<float>((r >> 16) & 0xFF) / 255.f;
                break;
            }
        }
        ReleaseSRWLockExclusive(&gLock);
        return handle;
    }

    void GrenadePropFrame(double nowSeconds)
    {
        ResolveApi();
        AcquireSRWLockExclusive(&gLock);
        ++gFrame;
        UpdateModel();
        void* orm = A.ok ? A.ormInstance() : nullptr;
        for (auto& g : gSlots) {
            if (!g.used) continue;
            if (!g.spawned) {
                // queued by Launch: spawn at the release point, clock starts now
                if (!orm || !gSet || !gReady) { g = Grenade{}; continue; }
                char name[48];
                sprintf_s(name, "sdmod_ia_gren_%u", gSpawnSeq++);
                g.uid = Hash32(name);
                g.t0 = nowSeconds;
                alignas(16) const qMatrix44 xf = Pose(g, 0.f);
                void* so = A.spawnXform(qSymbol{ g.uid }, gSet, xf, 0, nullptr, nullptr);
                if (!so) {
                    Log("grenade_prop: spawn of %s failed", name);
                    g = Grenade{};
                    continue;
                }
                g.spawned = true;
                PinBodies(so);
                MoveObj(so, xf);
                continue;
            }
            const float t = static_cast<float>(nowSeconds - g.t0);
            if (t >= g.flight + g.rest || t < 0.f) { DeleteSlot(g); continue; }
            void* so = FindObj(g.uid);
            if (!so) { g = Grenade{}; continue; } // removed by the engine
            PinBodies(so);
            MoveObj(so, Pose(g, t));
        }
        ReleaseSRWLockExclusive(&gLock);
    }

    void GrenadePropClear()
    {
        AcquireSRWLockExclusive(&gLock);
        for (auto& g : gSlots)
            if (g.used) DeleteSlot(g);
        if (gHeld && gSet && A.ok)
            if (void* orm = A.ormInstance()) A.release(orm, gSet);
        gHeld = false;
        gReady = false;
        gSet = nullptr; // looked up again: PropertySets can be reloaded with the session
        gLoggedMissing = false;
        ReleaseSRWLockExclusive(&gLock);
    }
}
