// Definitive Edition Bug Fixes runtime (qol_fixes) for Sleeping Dogs: Definitive Edition (GOG CL492282).
//
// 100% additive, zero stock archive edits, live-toggleable via the Native Scaleform Mod Manager:
//
//   Fix 1 — NPC Lower-Body Bullet Pass-Through (CollisionMeshBundle::LoadFixup 0x97AF0 &
//           CollisionMeshBundleInventory::Remove 0xAF5A0):
//     RagdollDefault Thigh/Calf and Ragdoll_Calvin Spine convex hulls in RagdollDefinitions.perm.bin
//     contain inverted and zero-normal Havok hkpConvexVerticesShape plane equations, creating an
//     ~80 cm bullet void from ankles to groin. Sanitizing m_planeEquations in place restores solid
//     lower-body bullet collisions; optionally widening RagdollDefault leg capsule m_radius by
//     +1.5 cm also closes the narrow center-crotch slit.
//
//   Fix 2 — Wei's Blue Jacket Sleeve Seam Kink (Illusion::BufferInventory::Add 0x8DFF0 &
//           Remove 0x94BE0, live 2-frame Buffer::OnUnload 0xA1F120 / OnLoad 0xA1E6A0 reload):
//     T_JACKETBASE VB1 (uid 0x82A48AAF, 4760 x 8 bytes) vertices v1161 and v1164 were accidentally
//     painted with ~13% Bip01 root weight (bone slot 0x16) during DE's Jiggle_L_Cuff pass, causing
//     a forearm zigzag kink. Merging that stray weight back onto bone slot 0x11 fixes the seam.
#include "qolfixes.hh"
#include "modmenu.hh"
#include "engine.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace sdmod
{
    namespace
    {
        using namespace eng;

        // ---- Verified GOG CL492282 engine addresses (prologue-checked by Resolve) ----
        constexpr Func kCollisionMeshBundleLoadFixup = {
            "CollisionMeshBundle::LoadFixup", 0, 0x97AF0,
            "48 89 4C 24 08 53 55 56 57 41 56 48 83 EC 40 48"
        };
        constexpr Func kCollisionMeshBundleRemove = {
            "CollisionMeshBundleInventory::Remove", 0, 0xAF5A0,
            "40 53 48 83 EC 20 48 8B DA E8 42 AE 0C 00 48 8B"
        };
        constexpr Func kBufferInvAdd = {
            "Illusion::BufferInventory::Add", 0, 0x8DFF0,
            "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48"
        };
        constexpr Func kBufferInvRemove = {
            "Illusion::BufferInventory::Remove", 0, 0x94BE0,
            "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9"
        };
        constexpr Func kBufferOnLoad = {
            "Illusion::Buffer::OnLoad", 0, 0xA1E6A0,
            "48 89 5C 24 08 57 48 83 EC 20 48 8D 99 90 00 00"
        };
        constexpr Func kBufferOnUnload = {
            "Illusion::Buffer::OnUnload", 0, 0xA1F120,
            "40 53 48 83 EC 20 48 8D 99 90 00 00 00 48 8D 0D"
        };
        constexpr Func kResInvGet = {
            "qResourceInventory::Get", 0, 0x16F060,
            "85 D2 74 4F 4C 8D 41 50 49 8B C0 4D 8D 48 20 4D"
        };

        constexpr uint32_t kConvexVerticesShapeVtblRva = 0x1A81B58u;
        constexpr uint32_t kConvexVerticesShapeType    = 0x405u;
        constexpr uint32_t kD3DResourceInventoryRva    = 0x2452850u;
        constexpr float    kLegRadiusWidenMeters       = 0.015f;

        // T_JACKETBASE VB1 target descriptor & vertex skinning bytes (4x uint8 bone idx + 4x uint8 weight)
        constexpr uint32_t kJacketVb1Uid      = 0x82A48AAFu;
        constexpr uint32_t kJacketVb1ByteSize = 0x94C0u;
        constexpr uint32_t kJacketVb1ElemSize = 8u;
        constexpr uint32_t kJacketVb1NumElems = 4760u;
        constexpr size_t   kOffV1161          = 0x2448u;
        constexpr size_t   kOffV1164          = 0x2460u;

        constexpr uint8_t kStockV1161[8] = { 0x11, 0x16, 0x15, 0x00, 0xC7, 0x22, 0x16, 0x00 };
        constexpr uint8_t kFixedV1161[8] = { 0x11, 0x15, 0x00, 0x00, 0xE9, 0x16, 0x00, 0x00 };
        constexpr uint8_t kStockV1164[8] = { 0x11, 0x16, 0x15, 0x00, 0xC0, 0x21, 0x1E, 0x00 };
        constexpr uint8_t kFixedV1164[8] = { 0x11, 0x15, 0x00, 0x00, 0xE1, 0x1E, 0x00, 0x00 };

        // ---- Typed engine function pointers ----
        using LoadFixup_t       = void* (__fastcall*)(void* bundle);
        using BundleRemove_t    = void  (__fastcall*)(void* inv, void* bundle);
        using BufferInvOp_t     = void  (__fastcall*)(void* inv, void* buf);
        using BufferLifecycle_t = void  (__fastcall*)(void* buf);
        using ResInvGet_t       = void* (__fastcall*)(void* inv, uint32_t uid);

        LoadFixup_t       gLoadFixup       = nullptr;
        BundleRemove_t    gBundleRemove    = nullptr;
        BufferInvOp_t     gBufferInvAdd    = nullptr;
        BufferInvOp_t     gBufferInvRemove = nullptr;
        BufferLifecycle_t gBufferOnLoad    = nullptr;
        BufferLifecycle_t gBufferOnUnload  = nullptr;
        ResInvGet_t       gResInvGet       = nullptr;

        // ---- Config & persistence ----
        struct QolConfig
        {
            bool fixNpcBulletHitboxes = true;
            bool widenLegHitboxes     = true;
            bool fixWeiJacketSleeve   = true;
            bool debugLog             = true;
        };

        QolConfig gCfg{};
        char      gIniPath[MAX_PATH]{};
        bool      gInstalled = false;

        // ---- Fix 1 state: tracked hkpConvexVerticesShape instances ----
        struct TrackedConvexShape
        {
            void* bundle = nullptr;
            void* shape  = nullptr;
            std::vector<std::array<float, 4>> origPlanes;
            std::vector<std::array<float, 4>> fixedPlanes;
            float origRadius   = 0.f;
            bool  isLegCapsule = false;
        };

        SRWLOCK                         gShapeLock = SRWLOCK_INIT;
        std::vector<TrackedConvexShape> gTrackedShapes;

        // ---- Fix 2 state: tracked T_JACKETBASE VB1 & 2-frame live reload ----
        enum class ReloadState : int
        {
            Idle = 0,
            UnloadPending,
            WaitUnload,
        };

        SRWLOCK           gJacketLock         = SRWLOCK_INIT;
        void*             gJacketVb1          = nullptr;
        ReloadState       gJacketReloadState  = ReloadState::Idle;
        int               gJacketWaitFrames   = 0;
        bool              gJacketAppliedFix   = false;
        std::atomic<bool> gJacketReloadActive{ false };

        template<class T>
        T Rd(const void* p, size_t off)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
        }

        template<class T>
        void Wr(void* p, size_t off, T val)
        {
            *reinterpret_cast<T*>(static_cast<uint8_t*>(p) + off) = val;
        }

        void SaveConfig()
        {
            if (!gIniPath[0]) return;
            auto wr = [](const char* key, int val) {
                char buf[32];
                sprintf_s(buf, "%d", val);
                WritePrivateProfileStringA("qol_fixes", key, buf, gIniPath);
            };
            wr("fix_npc_bullet_hitboxes", gCfg.fixNpcBulletHitboxes ? 1 : 0);
            wr("widen_leg_hitboxes",      gCfg.widenLegHitboxes ? 1 : 0);
            wr("fix_wei_jacket_sleeve",   gCfg.fixWeiJacketSleeve ? 1 : 0);
            wr("debug_log",               gCfg.debugLog ? 1 : 0);
        }

        // ---- Fix 1 helpers ----
        void ApplyConvexShapeLocked(const TrackedConvexShape& entry)
        {
            if (!entry.shape) return;
            auto* planeData = Rd<float(*)[4]>(entry.shape, 0x68);
            if (!planeData) return;

            if (gCfg.fixNpcBulletHitboxes) {
                const int32_t newSize = (entry.fixedPlanes.size() < 4)
                    ? 0
                    : static_cast<int32_t>(entry.fixedPlanes.size());
                if (newSize > 0) {
                    memcpy(planeData, entry.fixedPlanes.data(), static_cast<size_t>(newSize) * 16u);
                }
                std::atomic_thread_fence(std::memory_order_release);
                Wr<int32_t>(entry.shape, 0x70, newSize);
            } else {
                const int32_t origSize = static_cast<int32_t>(entry.origPlanes.size());
                if (origSize > 0) {
                    memcpy(planeData, entry.origPlanes.data(), static_cast<size_t>(origSize) * 16u);
                }
                std::atomic_thread_fence(std::memory_order_release);
                Wr<int32_t>(entry.shape, 0x70, origSize);
            }

            const float newRadius = (gCfg.widenLegHitboxes && entry.isLegCapsule)
                ? (entry.origRadius + kLegRadiusWidenMeters)
                : entry.origRadius;
            Wr<float>(entry.shape, 0x20, newRadius);
        }

        void ReapplyAllConvexShapes()
        {
            size_t count = 0;
            size_t legCount = 0;
            AcquireSRWLockExclusive(&gShapeLock);
            for (const auto& entry : gTrackedShapes) {
                ApplyConvexShapeLocked(entry);
                ++count;
                if (entry.isLegCapsule) ++legCount;
            }
            ReleaseSRWLockExclusive(&gShapeLock);

            if (gCfg.debugLog) {
                Log("qolfixes: reapplied %zu tracked convex shape(s) (%zu leg capsule(s)) [hitboxes=%d widenLegs=%d]",
                    count, legCount, gCfg.fixNpcBulletHitboxes ? 1 : 0, gCfg.widenLegHitboxes ? 1 : 0);
            }
        }

        void InspectAndSanitizeConvexShape(void* bundle, void* shape)
        {
            if (!shape) return;
            const uint64_t expectedVtbl = static_cast<uint64_t>(Base()) + kConvexVerticesShapeVtblRva;
            if (Rd<uint64_t>(shape, 0x00) != expectedVtbl) return;
            if (Rd<uint32_t>(shape, 0x10) != kConvexVerticesShapeType) return;

            // Never compact planes if connectivity data exists (it indexes into m_planeEquations).
            if (Rd<void*>(shape, 0x78) != nullptr) return;

            const float    origRadius    = Rd<float>(shape, 0x20);
            const uint8_t* rotVertsData  = Rd<const uint8_t*>(shape, 0x50);
            const int32_t  rotVertsSize  = Rd<int32_t>(shape, 0x58);
            const int32_t  numVertices   = Rd<int32_t>(shape, 0x60);
            auto*          planeData     = Rd<float(*)[4]>(shape, 0x68);
            const int32_t  origPlaneSize = Rd<int32_t>(shape, 0x70);

            if (!rotVertsData || !planeData) return;
            if (numVertices <= 0 || numVertices > 8192) return;
            if (rotVertsSize <= 0 || static_cast<int64_t>(rotVertsSize) * 4 < numVertices) return;
            if (origPlaneSize <= 0 || origPlaneSize > 65536) return;

            // Unpack 4-vertex SoA blocks (48 bytes: x[4] @ +0, y[4] @ +16, z[4] @ +32)
            std::vector<std::array<float, 3>> verts(static_cast<size_t>(numVertices));
            for (int32_t vi = 0; vi < numVertices; ++vi) {
                const size_t blk  = static_cast<size_t>(vi >> 2);
                const size_t lane = static_cast<size_t>(vi & 3);
                const uint8_t* bp = rotVertsData + blk * 48u;
                verts[static_cast<size_t>(vi)][0] = reinterpret_cast<const float*>(bp + 0)[lane];
                verts[static_cast<size_t>(vi)][1] = reinterpret_cast<const float*>(bp + 16)[lane];
                verts[static_cast<size_t>(vi)][2] = reinterpret_cast<const float*>(bp + 32)[lane];
            }

            std::vector<std::array<float, 4>> origPlanes;
            std::vector<std::array<float, 4>> fixedPlanes;
            origPlanes.reserve(static_cast<size_t>(origPlaneSize));
            fixedPlanes.reserve(static_cast<size_t>(origPlaneSize));

            int32_t zeroNormCount = 0;
            int32_t invertedCount = 0;

            for (int32_t pi = 0; pi < origPlaneSize; ++pi) {
                const float nx = planeData[pi][0];
                const float ny = planeData[pi][1];
                const float nz = planeData[pi][2];
                const float d  = planeData[pi][3];
                origPlanes.push_back({ nx, ny, nz, d });

                const float normSq = nx * nx + ny * ny + nz * nz;
                if (!std::isfinite(normSq) || !std::isfinite(d) || normSq < 0.25f) {
                    ++zeroNormCount;
                    continue;
                }

                bool valid = true;
                for (const auto& v : verts) {
                    const float dist = nx * v[0] + ny * v[1] + nz * v[2] + d;
                    if (!(dist <= 0.005f)) {
                        valid = false;
                        break;
                    }
                }
                if (!valid) {
                    ++invertedCount;
                    continue;
                }

                fixedPlanes.push_back({ nx, ny, nz, d });
            }

            if (fixedPlanes.size() >= static_cast<size_t>(origPlaneSize)) return;

            const bool isLegCapsule = (origPlaneSize == 687 || origPlaneSize == 684);
            const int32_t effectiveFixedSize = (fixedPlanes.size() < 4)
                ? 0
                : static_cast<int32_t>(fixedPlanes.size());

            TrackedConvexShape rec;
            rec.bundle       = bundle;
            rec.shape        = shape;
            rec.origPlanes   = std::move(origPlanes);
            rec.fixedPlanes  = std::move(fixedPlanes);
            rec.origRadius   = origRadius;
            rec.isLegCapsule = isLegCapsule;

            AcquireSRWLockExclusive(&gShapeLock);
            TrackedConvexShape* slot = nullptr;
            for (auto& existing : gTrackedShapes) {
                if (existing.shape == shape) {
                    existing = std::move(rec);
                    slot = &existing;
                    break;
                }
            }
            if (!slot) {
                gTrackedShapes.push_back(std::move(rec));
                slot = &gTrackedShapes.back();
            }
            ApplyConvexShapeLocked(*slot);
            ReleaseSRWLockExclusive(&gShapeLock);

            if (gCfg.fixNpcBulletHitboxes) {
                Log("qolfixes: fixed hkpConvexVerticesShape %p planes %d -> %d (removed %d inverted, %d zero-norm)%s",
                    shape, origPlaneSize, effectiveFixedSize, invertedCount, zeroNormCount,
                    (isLegCapsule && gCfg.widenLegHitboxes) ? " [+1.5cm leg radius]" : "");
            } else if (gCfg.debugLog) {
                Log("qolfixes: tracked hkpConvexVerticesShape %p planes %d (fix OFF; would fix -> %d, %d inverted, %d zero-norm)",
                    shape, origPlaneSize, effectiveFixedSize, invertedCount, zeroNormCount);
            }
        }

        void* __fastcall HookCollisionMeshBundleLoadFixup(void* bundle)
        {
            void* ret = gLoadFixup(bundle);
            if (!bundle) return ret;

            std::vector<void*> shapes;
            auto addUnique = [&shapes](void* s) {
                if (!s) return;
                if (std::find(shapes.begin(), shapes.end(), s) == shapes.end()) {
                    shapes.push_back(s);
                }
            };

            // 1. Traverse hkpListShape children at bundle +0x60
            if (uint8_t* listShape = Rd<uint8_t*>(bundle, 0x60)) {
                addUnique(listShape);
                uint8_t* childInfo  = Rd<uint8_t*>(listShape, 0x30);
                int32_t numChildren = Rd<int32_t>(listShape, 0x38);
                if (childInfo && numChildren > 0 && numChildren <= 65536) {
                    for (int32_t i = 0; i < numChildren; ++i) {
                        addUnique(Rd<void*>(childInfo, static_cast<size_t>(i) * 0x20u));
                    }
                }
            }

            // 2. Traverse CollisionMeshData* array at bundle +0x70 (count at +0x58) -> mShape at +0xC0
            const uint32_t numMeshes = Rd<uint32_t>(bundle, 0x58);
            uint8_t** meshes         = Rd<uint8_t**>(bundle, 0x70);
            if (meshes && numMeshes > 0 && numMeshes <= 65536) {
                for (uint32_t i = 0; i < numMeshes; ++i) {
                    if (uint8_t* meshData = meshes[i]) {
                        addUnique(Rd<void*>(meshData, 0xC0));
                    }
                }
            }

            for (void* s : shapes) {
                InspectAndSanitizeConvexShape(bundle, s);
            }
            return ret;
        }

        void __fastcall HookCollisionMeshBundleRemove(void* inv, void* bundle)
        {
            if (bundle) {
                size_t removed = 0;
                AcquireSRWLockExclusive(&gShapeLock);
                auto newEnd = std::remove_if(gTrackedShapes.begin(), gTrackedShapes.end(),
                    [bundle](const TrackedConvexShape& e) { return e.bundle == bundle; });
                removed = static_cast<size_t>(std::distance(newEnd, gTrackedShapes.end()));
                gTrackedShapes.erase(newEnd, gTrackedShapes.end());
                ReleaseSRWLockExclusive(&gShapeLock);

                if (removed > 0 && gCfg.debugLog) {
                    Log("qolfixes: untracked %zu convex shape(s) on bundle %p unload", removed, bundle);
                }
            }
            gBundleRemove(inv, bundle);
        }

        // ---- Fix 2 helpers ----
        uint8_t* GetBufferData(void* buf)
        {
            if (!buf) return nullptr;
            const int64_t rel = Rd<int64_t>(buf, 0x60);
            if (rel == 0) return nullptr;
            return static_cast<uint8_t*>(buf) + 0x60 + rel;
        }

        void WriteJacketVb1Bytes(uint8_t* data, bool applyFix)
        {
            memcpy(data + kOffV1161, applyFix ? kFixedV1161 : kStockV1161, 8);
            memcpy(data + kOffV1164, applyFix ? kFixedV1164 : kStockV1164, 8);
        }

        void ScheduleJacketReload()
        {
            AcquireSRWLockExclusive(&gJacketLock);
            if (gJacketVb1 != nullptr) {
                if (gJacketReloadState == ReloadState::Idle) {
                    if (gJacketAppliedFix != gCfg.fixWeiJacketSleeve) {
                        gJacketReloadState = ReloadState::UnloadPending;
                        gJacketWaitFrames  = 0;
                        gJacketReloadActive.store(true, std::memory_order_release);
                    }
                } else if (gJacketReloadState == ReloadState::UnloadPending) {
                    if (gJacketAppliedFix == gCfg.fixWeiJacketSleeve) {
                        gJacketReloadState = ReloadState::Idle;
                        gJacketReloadActive.store(false, std::memory_order_release);
                    }
                }
                // If already WaitUnload, QolFixesFrame will read the latest gCfg.fixWeiJacketSleeve on reload.
            }
            ReleaseSRWLockExclusive(&gJacketLock);
        }

        void __fastcall HookBufferInventoryAdd(void* inv, void* buf)
        {
            if (buf &&
                Rd<uint32_t>(buf, 0x18) == kJacketVb1Uid &&
                Rd<uint32_t>(buf, 0x5C) == kJacketVb1ByteSize &&
                Rd<uint32_t>(buf, 0x68) == kJacketVb1ElemSize &&
                Rd<uint32_t>(buf, 0x6C) == kJacketVb1NumElems)
            {
                uint8_t* data = GetBufferData(buf);
                if (data) {
                    const bool isStock =
                        memcmp(data + kOffV1161, kStockV1161, 8) == 0 &&
                        memcmp(data + kOffV1164, kStockV1164, 8) == 0;
                    const bool isFixed =
                        memcmp(data + kOffV1161, kFixedV1161, 8) == 0 &&
                        memcmp(data + kOffV1164, kFixedV1164, 8) == 0;

                    if (isStock || isFixed) {
                        bool wantFix = false;
                        AcquireSRWLockExclusive(&gJacketLock);
                        wantFix            = gCfg.fixWeiJacketSleeve;
                        gJacketVb1         = buf;
                        gJacketReloadState = ReloadState::Idle;
                        gJacketWaitFrames  = 0;
                        gJacketReloadActive.store(false, std::memory_order_release);
                        WriteJacketVb1Bytes(data, wantFix);
                        gJacketAppliedFix  = wantFix;
                        ReleaseSRWLockExclusive(&gJacketLock);

                        Log("qolfixes: T_JACKETBASE VB1 %p (uid 0x%08X) -> %s",
                            buf, kJacketVb1Uid,
                            wantFix ? "PATCHED (v1161/v1164 Bip01 weight merged to slot 0x11)" : "stock (fix OFF)");
                    } else if (gCfg.debugLog) {
                        Log("qolfixes: T_JACKETBASE VB1 %p byte signature mismatch (modified by another mod?); skipping patch", buf);
                    }
                }
            }
            gBufferInvAdd(inv, buf);
        }

        void __fastcall HookBufferInventoryRemove(void* inv, void* buf)
        {
            if (buf) {
                bool cleared = false;
                AcquireSRWLockExclusive(&gJacketLock);
                if (buf == gJacketVb1) {
                    gJacketVb1         = nullptr;
                    gJacketReloadState = ReloadState::Idle;
                    gJacketWaitFrames  = 0;
                    gJacketReloadActive.store(false, std::memory_order_release);
                    cleared = true;
                }
                ReleaseSRWLockExclusive(&gJacketLock);

                if (cleared && gCfg.debugLog) {
                    Log("qolfixes: T_JACKETBASE VB1 %p removed from BufferInventory", buf);
                }
            }
            gBufferInvRemove(inv, buf);
        }

        // ---- Mod Manager settings registration ----
        void ResetDefaults()
        {
            gCfg.fixNpcBulletHitboxes = true;
            gCfg.widenLegHitboxes     = true;
            gCfg.fixWeiJacketSleeve   = true;
            gCfg.debugLog             = true;
            SaveConfig();
            ReapplyAllConvexShapes();
            ScheduleJacketReload();
        }

        void RegisterSettings()
        {
            ModSettingsProvider prov;
            prov.modId       = "qol_fixes";
            prov.displayName = "DE Bug Fixes (Hitboxes & Jacket)";
            prov.pageTitle   = "DE BUG FIXES";
            prov.summary     = "Fixes Definitive Edition NPC lower-body bullet pass-through hitboxes and Wei's blue jacket sleeve seam kink.";
            prov.isEnabled   = []() {
                return gCfg.fixNpcBulletHitboxes || gCfg.widenLegHitboxes || gCfg.fixWeiJacketSleeve;
            };
            prov.onResetDefaults = []() {
                ResetDefaults();
            };
            prov.buildItems = [](std::vector<ModSettingItem>& out) {
                auto addToggle = [&](const char* label, const char* desc, bool* field, std::function<void()> onChange) {
                    ModSettingItem it;
                    it.label       = label;
                    it.description = desc;
                    it.kind        = ModSettingKind::Toggle;
                    it.offLabel    = "OFF";
                    it.onLabel     = "ON";
                    it.getBool     = [field]() { return *field; };
                    it.setBool     = [field, onChange](bool v) {
                        *field = v;
                        SaveConfig();
                        if (onChange) onChange();
                    };
                    out.push_back(std::move(it));
                };

                addToggle("Fix NPC Bullet Hitboxes",
                    "Remove corrupted Havok convex-hull planes causing bullets to pass through NPC thighs, calves, groin, and Calvin's spine.",
                    &gCfg.fixNpcBulletHitboxes,
                    []() { ReapplyAllConvexShapes(); });

                addToggle("Close Groin/Leg Hitbox Gap",
                    "Add +1.5 cm capsule radius to RagdollDefault thighs and calves to eliminate the narrow center-crotch slit.",
                    &gCfg.widenLegHitboxes,
                    []() { ReapplyAllConvexShapes(); });

                addToggle("Fix Wei Blue Jacket Sleeve",
                    "Fix the 2 stray Bip01-weighted seam vertices causing the forearm zigzag kink on Wei's blue jacket (live GPU reload).",
                    &gCfg.fixWeiJacketSleeve,
                    []() { ScheduleJacketReload(); });

                addToggle("Debug Logging",
                    "Write hitbox sanitization and vertex-buffer reload diagnostics to sdmod.log.",
                    &gCfg.debugLog,
                    nullptr);
            };

            RegisterModSettingsProvider(std::move(prov));
        }

        bool HookFunc(const Func& f, void* detour, void** orig)
        {
            void* p = Resolve(f);
            if (!p) {
                Log("qolfixes: resolve FAILED: %s", f.name);
                return false;
            }
            if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
                Log("qolfixes: hook FAILED: %s", f.name);
                return false;
            }
            Log("qolfixes: hooked %s at +%llX", f.name,
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p) - Base()));
            return true;
        }
    } // anonymous namespace

    void InstallQolFixes(const std::vector<Mod>& mods)
    {
        if (gInstalled) return;

        const Mod* qolMod = nullptr;
        for (const auto& m : mods) {
            if (m.id == "qol_fixes") {
                qolMod = &m;
                break;
            }
        }
        if (!qolMod) return;
        gInstalled = true;

        GetFullPathNameA((qolMod->dir + "\\mod.ini").c_str(), MAX_PATH, gIniPath, nullptr);
        gCfg.fixNpcBulletHitboxes = GetPrivateProfileIntA("qol_fixes", "fix_npc_bullet_hitboxes", 1, gIniPath) != 0;
        gCfg.widenLegHitboxes     = GetPrivateProfileIntA("qol_fixes", "widen_leg_hitboxes",      1, gIniPath) != 0;
        gCfg.fixWeiJacketSleeve   = GetPrivateProfileIntA("qol_fixes", "fix_wei_jacket_sleeve",   1, gIniPath) != 0;
        gCfg.debugLog             = GetPrivateProfileIntA("qol_fixes", "debug_log",               1, gIniPath) != 0;

        // Resolve live-reload APIs for Fix 2
        gBufferOnLoad   = reinterpret_cast<BufferLifecycle_t>(Resolve(kBufferOnLoad));
        gBufferOnUnload = reinterpret_cast<BufferLifecycle_t>(Resolve(kBufferOnUnload));
        gResInvGet      = reinterpret_cast<ResInvGet_t>(Resolve(kResInvGet));

        // Install Fix 1 hooks
        const bool okLoadFixup = HookFunc(kCollisionMeshBundleLoadFixup,
            reinterpret_cast<void*>(&HookCollisionMeshBundleLoadFixup), reinterpret_cast<void**>(&gLoadFixup));
        const bool okBundleRemove = HookFunc(kCollisionMeshBundleRemove,
            reinterpret_cast<void*>(&HookCollisionMeshBundleRemove), reinterpret_cast<void**>(&gBundleRemove));

        // Install Fix 2 hooks
        const bool okBufAdd = HookFunc(kBufferInvAdd,
            reinterpret_cast<void*>(&HookBufferInventoryAdd), reinterpret_cast<void**>(&gBufferInvAdd));
        const bool okBufRem = HookFunc(kBufferInvRemove,
            reinterpret_cast<void*>(&HookBufferInventoryRemove), reinterpret_cast<void**>(&gBufferInvRemove));

        RegisterSettings();

        Log("qolfixes: active (hitboxes=%d widenLegs=%d jacket=%d debug=%d | hooks: fixup=%d brem=%d bufAdd=%d bufRem=%d | liveReload: %d)",
            gCfg.fixNpcBulletHitboxes ? 1 : 0,
            gCfg.widenLegHitboxes ? 1 : 0,
            gCfg.fixWeiJacketSleeve ? 1 : 0,
            gCfg.debugLog ? 1 : 0,
            okLoadFixup ? 1 : 0,
            okBundleRemove ? 1 : 0,
            okBufAdd ? 1 : 0,
            okBufRem ? 1 : 0,
            (gBufferOnLoad && gBufferOnUnload && gResInvGet) ? 1 : 0);
    }

    void QolFixesFrame()
    {
        if (!gInstalled || !gJacketReloadActive.load(std::memory_order_acquire)) return;

        bool loggedReload = false;
        void* reloadedBuf = nullptr;
        bool reloadedFix  = false;
        int waitedFrames  = 0;
        bool wasUnloaded  = false;

        AcquireSRWLockExclusive(&gJacketLock);
        if (!gJacketVb1 || !gBufferOnUnload || !gBufferOnLoad) {
            gJacketReloadState = ReloadState::Idle;
            gJacketWaitFrames  = 0;
            gJacketReloadActive.store(false, std::memory_order_release);
        } else if (gJacketReloadState == ReloadState::UnloadPending) {
            gBufferOnUnload(gJacketVb1);
            gJacketReloadState = ReloadState::WaitUnload;
            gJacketWaitFrames  = 0;
        } else if (gJacketReloadState == ReloadState::WaitUnload) {
            ++gJacketWaitFrames;
            void* d3dInv = reinterpret_cast<void*>(Base() + kD3DResourceInventoryRva);
            const bool unloaded = (gResInvGet != nullptr) && (gResInvGet(d3dInv, kJacketVb1Uid) == nullptr);
            if (unloaded || gJacketWaitFrames >= 30) {
                uint8_t* data = GetBufferData(gJacketVb1);
                const bool wantFix = gCfg.fixWeiJacketSleeve;
                if (data) {
                    WriteJacketVb1Bytes(data, wantFix);
                }
                gBufferOnLoad(gJacketVb1);
                gJacketAppliedFix  = wantFix;
                gJacketReloadState = ReloadState::Idle;
                waitedFrames       = gJacketWaitFrames;
                gJacketWaitFrames  = 0;
                gJacketReloadActive.store(false, std::memory_order_release);

                loggedReload = true;
                reloadedBuf  = gJacketVb1;
                reloadedFix  = wantFix;
                wasUnloaded  = unloaded;
            }
        } else {
            gJacketReloadActive.store(false, std::memory_order_release);
        }
        ReleaseSRWLockExclusive(&gJacketLock);

        if (loggedReload) {
            Log("qolfixes: reloaded T_JACKETBASE VB1 %p -> %s (waited %d frame(s), d3dUnloaded=%d)",
                reloadedBuf, reloadedFix ? "FIXED" : "STOCK", waitedFrames, wasUnloaded ? 1 : 0);
        }
    }
}
