// TrueCrowd definition-lookup guard + diagnostics, and spawned-object physics activation.
//
// GOG 0x440B00 (StreamedResourceComponent TrueCrowd set setup): resolves the set's
// component_StreamedResource, reads EntityType (u32 at +0x20) and searches the TrueCrowd
// definition table (count at table+0x3E0, uid at table+0x3E4 + i*0x50C). With no match it passes
// index -1 to the builder (0x4401D0), which then dereferences an empty array (crash). The guard
// logs the values and returns null (its caller at 0x440C44 handles null) instead of crashing.
//
// Physics (addr/WEAPON_PHYSICS.md): a weapon's rigid body is created from its model when the
// animation component attaches; the game makes a dropped weapon physical by
// RigidBody::SetMotionType(rb, 0x80). Spawned weapons never get that, so ActivatePhysics() does
// 0x100 (keyframed) then 0x80 (simulated) on every RigidBodyComponent of the object.
#include "engine.hh"
#include "content.hh"
#include "jason.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <limits>
#include <set>
#include <unordered_map>
#include <vector>
extern "C" {
#include "../third_party/minhook/buffer.h"
}

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s);
    static constexpr Func kTrueCrowdLookup = { "StreamedResource TrueCrowd definition lookup", 0, 0x440B00, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC" };
    static constexpr Func kGetPropSetProp = { "qPropertySet::Get<qPropertySet>", 0, 0x1E9F60, "44 89 44 24 18 48 89 54 24 10 48 89 4C 24" };
    static constexpr Func kResolveSet = { "qPropertySet resolve", 0, 0x1F6FC0, "48 89 4C 24 08 48 83 EC 18 48 8B 44 24 20" };
    static constexpr Func kGetComponent = { "SimObject::GetComponentOfType", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33" };
    static constexpr Func kGetComponentNext = { "SimObject::GetComponentOfTypeNext", 0, 0x190AC0, "48 89 5C 24 08 8B 59 60 45 8B D0 44 8B DA" };
    static constexpr Func kSetMotionType = { "RigidBody::SetMotionType", 0, 0xB15A0, "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF" };
    static constexpr Func kSetCollisionLayer = { "RigidBody::SetCollisionLayer", 0, 0xB0710, "48 8B 81 A8 00 00 00 45 33 D2 41 83 F8 FF" };
    static constexpr uint32_t kSymStreamedResource = 0x23AE1B4; // qSymbol filled at runtime
    static constexpr uint32_t kRigidBodyTypeUid = 0x208165C;    // u32 filled at runtime

    using Lookup_t = void*(__fastcall*)(uint8_t*, void*, uint8_t*);
    using GetProp_t = void*(__fastcall*)(void*, const void*, uint32_t);
    using Resolve_t = uint8_t*(__fastcall*)(void*);
    bool gTraceSpawn; // set by content.cc around debug spawns
    static Lookup_t gLookup;
    static GetProp_t gGetProp;
    static Resolve_t gResolveSet;
    static bool gIncheonPlayerVisual;
    static void* gIncheonVisualSignature;
    static std::atomic<void*> gJasonVisualSignatures[8]{};
    using SwapResource = void(__fastcall*)(uint8_t*, unsigned, const qSymbol&, const qSymbol&, unsigned*);
    static SwapResource gIncheonSwap;

    static void RememberJasonSignature(void* sig)
    {
        if (!sig) return;
        for (auto& slot : gJasonVisualSignatures) {
            void* cur = slot.load(std::memory_order_acquire);
            if (cur == sig) return;
            if (!cur && slot.compare_exchange_strong(cur, sig, std::memory_order_release, std::memory_order_relaxed))
                return;
        }
        gJasonVisualSignatures[0].store(sig, std::memory_order_release);
    }

    static bool IsJasonVisualSignature(void* sig)
    {
        if (!sig) return false;
        for (const auto& slot : gJasonVisualSignatures) {
            if (slot.load(std::memory_order_acquire) == sig) return true;
        }
        return false;
    }

    static void __fastcall HookIncheonSwap(uint8_t* component, unsigned slot, const qSymbol& model,
        const qSymbol& texture, unsigned* tint)
    {
        void* sig = component ? *reinterpret_cast<void**>(component + 0x110) : nullptr;
        if (IncheonSessionActive() && gIncheonVisualSignature && sig == gIncheonVisualSignature)
            return;
        if (!IncheonSessionActive() && IsJasonModelEnabled() && IsJasonVisualSignature(sig))
            return;
        gIncheonSwap(component, slot, model, texture, tint);
    }

    using GetKeyframe = bool(__fastcall*)(uint8_t*, void*, void*);
    static GetKeyframe gGetKeyframe;
    using UpdateRigidBodyPose = void(__fastcall*)(uint8_t*);
    static UpdateRigidBodyPose gUpdateRigidBodyPose;
    using UpdateRigidBodyShape = void(__fastcall*)(uint8_t*, void*, void*, float);
    static UpdateRigidBodyShape gUpdateRigidBodyShape;
    static std::unordered_map<const uint8_t*, uint32_t> gFixedScenery;
    static SRWLOCK gFixedSceneryLock = SRWLOCK_INIT;

    static bool IsFixedScenery(const uint8_t* body, uint32_t owner)
    {
        AcquireSRWLockShared(&gFixedSceneryLock);
        const auto found = gFixedScenery.find(body);
        const bool fixed = found != gFixedScenery.end() && found->second == owner;
        ReleaseSRWLockShared(&gFixedSceneryLock);
        return fixed;
    }

    static void RegisterFixedScenery(const uint8_t* body, uint32_t owner)
    {
        AcquireSRWLockExclusive(&gFixedSceneryLock);
        gFixedScenery[body] = owner;
        ReleaseSRWLockExclusive(&gFixedSceneryLock);
    }
    static void(__fastcall* gFinalizeStreamedResource)(void*);
    static void(__fastcall* gLinkResourceHandle)(void*, void*);

    static void __fastcall HookIncheonResourceHandle(void* inventory, void* handle)
    {
        // The caller has already cleared and unlinked the handle. An unknown
        // inventory leaves it unresolved, as with the native invalid-type case.
        if (!inventory && IncheonSessionActive()) {
            static volatile LONG reports = 0;
            if (InterlockedIncrement(&reports) <= 8)
                Log("incheon: skipped binding a resource handle with no inventory");
            return;
        }
        gLinkResourceHandle(inventory, handle);
    }

    using CastRay = bool(__fastcall*)(void*, void*);
    static CastRay gCastSceneVisibilityRay;
    using CastRayLeaf = float(__fastcall*)(const uint8_t*, const uint8_t*, int);
    static CastRayLeaf gCastRayLeaf;
    using CastRayLeafHits = float(__fastcall*)(const uint8_t*, const uint8_t*);
    static CastRayLeafHits gCastRayLeafHits;
    using ProcessBodyPair = uint8_t*(__fastcall*)(const uintptr_t* const* const*, void*, uint8_t*, void*, void*);
    static ProcessBodyPair gProcessBodyPair;

    static bool IncheonShapeTable(uintptr_t table)
    {
        const auto rva = table - Base();
        return rva >= 0x162B000 && rva < 0x2021000; // GOG image .rdata
    }

    static bool ValidIncheonRayShape(const uint8_t* leaf)
    {
        // The native leaf callback treats a null shape as an empty leaf.
        __try {
            const auto* record = leaf + static_cast<int8_t>(leaf[5]);
            const auto shape = *reinterpret_cast<const uintptr_t* const*>(record);
            if (!shape) return true;
            return IncheonShapeTable(*shape);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static bool SkipIncheonRayLeaf(const uint8_t* leaf)
    {
        if (!IncheonSessionActive() || ValidIncheonRayShape(leaf)) return false;
        static volatile LONG reports = 0;
        if (InterlockedIncrement(&reports) <= 8)
            Log("incheon: skipped an invalid shape in a physics ray");
        return true;
    }

    static float __fastcall CastIncheonRayLeaf(const uint8_t* query, const uint8_t* leaf, int index)
    {
        if (!SkipIncheonRayLeaf(leaf)) return gCastRayLeaf(query, leaf, index);
        // Preserve the closest hit already collected, as for an empty leaf.
        const auto* results = *reinterpret_cast<const uint8_t* const*>(query + 0x18);
        return *reinterpret_cast<const float*>(results + static_cast<ptrdiff_t>(index) * 0x60 + 0x10);
    }

    static float __fastcall CastIncheonRayLeafHits(const uint8_t* query, const uint8_t* leaf)
    {
        if (!SkipIncheonRayLeaf(leaf)) return gCastRayLeafHits(query, leaf);
        return *reinterpret_cast<const float*>(query + 0x10);
    }

    static bool ValidIncheonBodyPair(const uintptr_t* const* const* bodies)
    {
        __try {
            return IncheonShapeTable(**bodies[0]) && IncheonShapeTable(**bodies[1]);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static uint8_t* __fastcall ProcessIncheonBodyPair(const uintptr_t* const* const* bodies, void* agent,
        uint8_t* contact, void* output, void* context)
    {
        if (!IncheonSessionActive() || ValidIncheonBodyPair(bodies))
            return gProcessBodyPair(bodies, agent, contact, output, context);
        static volatile LONG reports = 0;
        if (InterlockedIncrement(&reports) <= 8)
            Log("incheon: skipped a collision pair with an invalid shape");
        return contact + 0x20; // Native return for an empty contact.
    }

    using InitConvexContact = void(__fastcall*)(void*, const uintptr_t*, const uintptr_t*, const void*);
    using UpdateConvexContact = void(__fastcall*)(const uintptr_t* const* const*, void*, uint8_t*, void*,
        void*, void*, uint32_t, void*);
    static InitConvexContact gInitConvexContact;
    static UpdateConvexContact gUpdateConvexContact;

    static bool ValidIncheonShape(const uintptr_t* shape)
    {
        if (!shape || !IncheonShapeTable(*shape)) return false;
        const auto type = *reinterpret_cast<const uint8_t*>(reinterpret_cast<const uint8_t*>(shape) + 0x10);
        return type < 35; // hkpCollisionDispatcher m_agent3Types is 35x35 (0x23)
    }

    static bool ValidIncheonConvexShapes(const uintptr_t* first, const uintptr_t* second)
    {
        __try {
            return ValidIncheonShape(first) && ValidIncheonShape(second);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static uint32_t IncheonContactOwner(const uintptr_t* const* collidable)
    {
        __try {
            auto* root = reinterpret_cast<const uint8_t*>(collidable);
            for (unsigned depth = 0; root && depth < 8; ++depth) {
                if (auto* parent = *reinterpret_cast<const uint8_t* const*>(root + 0x18)) {
                    root = parent;
                    continue;
                }
                if (*reinterpret_cast<const int8_t*>(root + 0x20) != -0x20) break;
                auto* data = *reinterpret_cast<const uint8_t* const*>(root - 8);
                auto* component = data ? *reinterpret_cast<const uint8_t* const*>(data + 0x18) : nullptr;
                auto* object = component ? *reinterpret_cast<const uint8_t* const*>(component + 0x28) : nullptr;
                return object ? *reinterpret_cast<const uint32_t*>(object + 0x48) : 0;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return 0;
    }

    static void __fastcall InitIncheonConvexContact(void* agent, const uintptr_t* first,
        const uintptr_t* second, const void* transform)
    {
        if (!IncheonSessionActive() || ValidIncheonConvexShapes(first, second))
            gInitConvexContact(agent, first, second, transform);
    }

    static void __fastcall UpdateIncheonConvexContact(const uintptr_t* const* const* bodies, void* agent,
        uint8_t* cache, void* contact, void* transform, void* allocator, uint32_t flags, void* output)
    {
        if (!IncheonSessionActive() || ValidIncheonBodyPair(bodies)) {
            gUpdateConvexContact(bodies, agent, cache, contact, transform, allocator, flags, output);
            return;
        }
        cache[0xB] &= ~0x10; // Clear the native pending contact flag.
        static volatile LONG reports = 0;
        if (InterlockedIncrement(&reports) <= 8)
            Log("incheon: discarded a stale convex contact for objects %08X and %08X",
                IncheonContactOwner(bodies[0]), IncheonContactOwner(bodies[1]));
    }

    using PredictConvexContact = void(__fastcall*)(const uintptr_t* const* const*, void*,
        const void*, const void*, void*, void*, void*);
    static PredictConvexContact gPredictConvexContact;

    static void __fastcall PredictIncheonConvexContact(const uintptr_t* const* const* bodies,
        void* transform, const void* distance, const void* motion, void* timing, void* cache, void* context)
    {
        // Havok subsequently calls UpdateIncheonConvexContact for this same pair.
        // Let that callback clear a retired pair without entering the predictor,
        // which calls into both shapes to obtain their supporting vertices.
        if (!IncheonSessionActive() || ValidIncheonBodyPair(bodies)) {
            gPredictConvexContact(bodies, transform, distance, motion, timing, cache, context);
            return;
        }
        static volatile LONG reports = 0;
        if (InterlockedIncrement(&reports) <= 8)
            Log("incheon: discarded a stale predictive contact for objects %08X and %08X",
                IncheonContactOwner(bodies[0]), IncheonContactOwner(bodies[1]));
    }

    using ConvexSeparatingNormal = void(__fastcall*)(const uintptr_t* const* const*, void*, void*, float*);
    static ConvexSeparatingNormal gConvexSeparatingNormal;

    static void __fastcall IncheonConvexSeparatingNormal(const uintptr_t* const* const* bodies,
        void* agent, void* cache, float* normal)
    {
        if (!IncheonSessionActive() || ValidIncheonBodyPair(bodies)) {
            gConvexSeparatingNormal(bodies, agent, cache, normal);
            return;
        }
        // The dispatcher interprets w as separation distance. Report a distant
        // pair so the native dispatcher retires its previous contact.
        normal[0] = normal[1] = normal[2] = 0.f;
        normal[3] = (std::numeric_limits<float>::max)();
        static volatile LONG reports = 0;
        if (InterlockedIncrement(&reports) <= 8)
            Log("incheon: cleared stale separating contact for objects %08X and %08X",
                IncheonContactOwner(bodies[0]), IncheonContactOwner(bodies[1]));
    }

    using ProcessConvexPair = void(__fastcall*)(void*, const uintptr_t* const*, const uintptr_t* const*,
        void*, void*);
    static ProcessConvexPair gProcessConvexPair;

    static bool ValidIncheonConvexPair(const uintptr_t* const* first, const uintptr_t* const* second)
    {
        __try {
            return first && second && ValidIncheonConvexShapes(*first, *second);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static void __fastcall ProcessIncheonConvexPair(void* agent, const uintptr_t* const* first,
        const uintptr_t* const* second, void* input, void* output)
    {
        // This dispatcher can run on a Havok worker after the game thread has
        // refreshed the owning rigid body. A retired shape has no contact to add.
        if (!IncheonSessionActive() || ValidIncheonConvexPair(first, second)) {
            gProcessConvexPair(agent, first, second, input, output);
            return;
        }
        static volatile LONG reports = 0;
        if (InterlockedIncrement(&reports) <= 8)
            Log("incheon: discarded a queued convex pair for objects %08X and %08X",
                IncheonContactOwner(first), IncheonContactOwner(second));
    }

    using AddCollisionAgent = void(__fastcall*)(const uintptr_t* const*, const uintptr_t* const*, void*);
    static AddCollisionAgent gAddCollisionAgent;

    static bool ValidIncheonAgentPair(const uintptr_t* const* first, const uintptr_t* const* second, void* input)
    {
        __try {
            if (!first || !second || !input) return false;
            const auto* s0 = *first;
            const auto* s1 = *second;
            if (!ValidIncheonShape(s0) || !ValidIncheonShape(s1)) return false;
            const auto t0 = *reinterpret_cast<const uint8_t*>(reinterpret_cast<const uint8_t*>(s0) + 0x10);
            const auto t1 = *reinterpret_cast<const uint8_t*>(reinterpret_cast<const uint8_t*>(s1) + 0x10);
            // If neither shape is a wrapper (0x0E), verify the exact agent3 createFunc in the
            // dispatcher table before hkAgentNnMachine_CreateAgent calls [rax + r13] at +D409CE.
            if (t0 != 0x0E && t1 != 0x0E) {
                const auto* disp = *reinterpret_cast<const uint8_t* const*>(input);
                if (!disp) return false;
                const bool alt = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(input) + 0x28) != 0;
                const size_t tableOff = alt ? 0x1B20u : 0x1650u;
                const uint8_t agentType = disp[tableOff + static_cast<size_t>(t0) * 35u + t1];
                if (agentType >= 64) return false;
                const auto createFn = *reinterpret_cast<const uintptr_t*>(
                    disp + (static_cast<size_t>(agentType) + 0x49u) * 0x70u);
                const auto rva = createFn - Base();
                if (rva >= 0x162A000u) return false;
            }
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static void __fastcall AddIncheonCollisionAgent(const uintptr_t* const* first,
        const uintptr_t* const* second, void* input)
    {
        if (ValidIncheonAgentPair(first, second, input)) {
            gAddCollisionAgent(first, second, input);
            return;
        }
        static volatile LONG reports = 0;
        if (InterlockedIncrement(&reports) <= 8)
            Log("incheon: skipped invalid collision agent pair for objects %08X and %08X",
                IncheonContactOwner(first), IncheonContactOwner(second));
    }

    using StepPhysics = int(__fastcall*)(void*, void*, void*, float);
    static StepPhysics gStepPhysics;

    static int __fastcall StepIncheonPhysics(void* world, void* queue, void* pool, float dt)
    {
        if (!IncheonSessionActive() || !queue) return gStepPhysics(world, queue, pool, dt);

        using Begin = int(__fastcall*)(void*, void*, float);
        using Process = void(__fastcall*)(void*, bool);
        using End = int(__fastcall*)(void*, void*, void*);
        static constexpr Func beginStep{"Havok begin physics step", 0, 0xD5C110,
            "48 89 5C 24 08 57 48 83 EC 30 48 83 79 78 00"};
        static constexpr Func processJobs{"Havok process job queue", 0, 0xC63FB0,
            "40 55 41 56 48 81 EC 28 01 00 00 44 0F B6 F2"};
        static constexpr Func endStep{"Havok finish physics step", 0, 0xD5C170,
            "40 53 48 83 EC 20 48 8B D9 48 8B 49 10 48 8B 01"};
        static const auto begin = reinterpret_cast<Begin>(Resolve(beginStep));
        static const auto process = reinterpret_cast<Process>(Resolve(processJobs));
        static const auto end = reinterpret_cast<End>(Resolve(endStep));
        if (!begin || !process || !end) return gStepPhysics(world, queue, pool, dt);

        // Keep the stock Havok simulation and its job dependencies. Drain the
        // queue on the game thread so collision jobs cannot race each other
        // while processing an imported body's pending contacts.
        const int result = begin(world, queue, dt);
        if (result) return result;
        process(queue, true);
        return end(world, queue, pool);
    }

    static bool __fastcall CastSceneVisibilityRay(void* physics, void* ray)
    {
        if (IncheonSessionActive()) {
            if (!ray) return false;
            const auto* coordinates = static_cast<const float*>(ray);
            // This call accepts a false result and abandons the current visibility
            // query. Havok assumes both positions are valid world coordinates.
            for (int axis : {0, 1, 2, 4, 5, 6}) {
                if (std::fabs(coordinates[axis]) < 16384.f) continue;
                static volatile LONG reports = 0;
                if (InterlockedIncrement(&reports) <= 8)
                    Log("incheon: skipped a visibility query outside valid world coordinates (%s axis %d = %g)",
                        axis < 4 ? "start" : "end", axis % 4, coordinates[axis]);
                return false;
            }
        }
        return gCastSceneVisibilityRay(physics, ray);
    }

    static void InstallSceneVisibilityCast()
    {
        static constexpr Func call{"Scene visibility ray call", 0, 0x57572B, "E8 D0 C3 B2 FF 84 C0"};
        auto* site = static_cast<uint8_t*>(Resolve(call));
        if (!site) return;
        auto* relay = static_cast<uint8_t*>(AllocateBuffer(site));
        if (!relay) return;
        // Jump without touching any of the incoming registers.
        const uint8_t jump[] = {0xFF, 0x25, 0, 0, 0, 0};
        const auto target = reinterpret_cast<uintptr_t>(&CastSceneVisibilityRay);
        memcpy(relay, jump, sizeof(jump));
        memcpy(relay + sizeof(jump), &target, sizeof(target));
        const auto distance = reinterpret_cast<intptr_t>(relay) - reinterpret_cast<intptr_t>(site + 5);
        DWORD protection;
        if (distance < INT32_MIN || distance > INT32_MAX ||
            !VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &protection)) {
            FreeBuffer(relay);
            return;
        }
        gCastSceneVisibilityRay = reinterpret_cast<CastRay>(Base() + 0xA1B00);
        const auto relative = static_cast<int32_t>(distance);
        FlushInstructionCache(GetCurrentProcess(), relay, sizeof(jump) + sizeof(target));
        memcpy(site + 1, &relative, sizeof(relative));
        FlushInstructionCache(GetCurrentProcess(), site, 5);
        VirtualProtect(site, 5, protection, &protection);
        Log("incheon: guarded the scene visibility ray call");
    }

    using ShapeCastDispatch = void(__fastcall*)(const uintptr_t* const*, const uintptr_t* const*,
        void*, void*, void*);

    static void __fastcall DispatchIncheonShapeCast(const uintptr_t* const* first,
        const uintptr_t* const* second, void* input, void* hit, void* collector, ShapeCastDispatch native)
    {
        if (!IncheonSessionActive() || ValidIncheonConvexPair(first, second))
            native(first, second, input, hit, collector);
    }

    static void InstallIncheonShapeCastDispatch(const Func& dispatch, bool earlyOut)
    {
        const size_t callSize = earlyOut ? 8 : 7;
        auto* site = static_cast<uint8_t*>(Resolve(dispatch));
        if (!site) return;
        auto* relay = static_cast<uint8_t*>(AllocateBuffer(site));
        if (!relay) return;
        uint8_t code[] = {
            0x4C, 0x8B, 0x94, 0xC7, 0x60, 0x0C, 0, 0, // r10 = original dispatch entry
            0x48, 0x83, 0xEC, 0x38,                     // aligned frame for the six arguments
            0x4C, 0x8B, 0x5C, 0x24, 0x60,               // r11 = original fifth argument
            0x4C, 0x89, 0x5C, 0x24, 0x20,               // forward the collector as argument five
            0x4C, 0x89, 0x54, 0x24, 0x28,               // pass the original callback as argument six
            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,       // mov rax, DispatchIncheonShapeCast
            0xFF, 0xD0,                                 // call rax
            0x48, 0x83, 0xC4, 0x38, 0xC3              // restore the frame and return
        };
        static_assert(sizeof(code) <= MEMORY_SLOT_SIZE);
        if (earlyOut) {
            code[0] = 0x4D; // The early-out dispatch table is based in r15.
            code[4] = 0x50;
        }
        const auto guard = reinterpret_cast<uintptr_t>(&DispatchIncheonShapeCast);
        memcpy(code + 29, &guard, sizeof(guard));
        const auto delta = reinterpret_cast<intptr_t>(relay) - reinterpret_cast<intptr_t>(site + 5);
        DWORD protection;
        if (delta < INT32_MIN || delta > INT32_MAX || !VirtualProtect(site, callSize, PAGE_EXECUTE_READWRITE, &protection)) {
            FreeBuffer(relay);
            return;
        }
        memcpy(relay, code, sizeof(code));
        FlushInstructionCache(GetCurrentProcess(), relay, sizeof(code));
        uint8_t patch[] = {0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90};
        const auto relative = static_cast<int32_t>(delta);
        memcpy(patch + 1, &relative, sizeof(relative));
        memcpy(site, patch, callSize);
        FlushInstructionCache(GetCurrentProcess(), site, callSize);
        VirtualProtect(site, callSize, protection, &protection);
        Log("incheon: guarded %s", dispatch.name);
    }

    static void InstallEmptyCollectionCheck()
    {
        static constexpr Func check{"Havok shape collection agent", 0, 0xCF4152,
            "48 8B 10 48 8B C8 48 8B F0 FF 52 08"};
        auto* site = static_cast<uint8_t*>(Resolve(check));
        if (!site) return;
        auto* relay = static_cast<uint8_t*>(AllocateBuffer(site));
        if (!relay) return;
        // The constructor has already prepared its empty child array. If the
        // shape supplied no container, use the native empty-array epilogue.
        uint8_t code[] = {
            0x48, 0x85, 0xC0, 0x74, 11,             // test rax, rax; je empty
            0x48, 0x8B, 0x10, 0x48, 0x8B, 0xC8,    // original container/vtable loads
            0xE9, 0, 0, 0, 0,                      // resume
            0xE9, 0, 0, 0, 0                       // empty
        };
        const auto entry = reinterpret_cast<intptr_t>(relay) - reinterpret_cast<intptr_t>(site + 5);
        const auto resume = reinterpret_cast<intptr_t>(site + 6) - reinterpret_cast<intptr_t>(relay + 16);
        const auto empty = static_cast<intptr_t>(Base() + 0xCF42A2) - reinterpret_cast<intptr_t>(relay + sizeof(code));
        DWORD protection;
        if (entry < INT32_MIN || entry > INT32_MAX || resume < INT32_MIN || resume > INT32_MAX ||
            empty < INT32_MIN || empty > INT32_MAX || !VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &protection)) {
            FreeBuffer(relay);
            return;
        }
        const auto resumeOffset = static_cast<int32_t>(resume);
        const auto emptyOffset = static_cast<int32_t>(empty);
        memcpy(code + 12, &resumeOffset, sizeof(resumeOffset));
        memcpy(code + 17, &emptyOffset, sizeof(emptyOffset));
        memcpy(relay, code, sizeof(code));
        FlushInstructionCache(GetCurrentProcess(), relay, sizeof(code));
        uint8_t jump[] = {0xE9, 0, 0, 0, 0, 0x90};
        const auto entryOffset = static_cast<int32_t>(entry);
        memcpy(jump + 1, &entryOffset, sizeof(entryOffset));
        memcpy(site, jump, sizeof(jump));
        FlushInstructionCache(GetCurrentProcess(), site, sizeof(jump));
        VirtualProtect(site, sizeof(jump), protection, &protection);
        Log("incheon: guarded empty shape collections");
    }

    static void InstallMissingBodyResourceCheck(const Func& check, uint32_t nextBody)
    {
        auto* site = static_cast<uint8_t*>(Resolve(check));
        if (!site) return;
        auto* relay = static_cast<uint8_t*>(AllocateBuffer(site));
        if (!relay) return;
        // A missing collision resource follows the same path as any body
        // outside the requested class. The native loop still cleans up its handle.
        uint8_t code[] = {
            0x48, 0x85, 0xC0, 0x74, 12,                    // test rax, rax; je missing
            0x83, 0xB8, 0xC8, 0, 0, 0, 2,                  // original cmp [rax+0xC8], 2
            0xE9, 0, 0, 0, 0,                              // continue at original branch
            0xE9, 0, 0, 0, 0                               // missing: advance to the next body
        };
        const auto entry = reinterpret_cast<intptr_t>(relay) - reinterpret_cast<intptr_t>(site + 5);
        const auto resume = reinterpret_cast<intptr_t>(site + 7) - reinterpret_cast<intptr_t>(relay + 17);
        const auto skip = static_cast<intptr_t>(Base() + nextBody) - reinterpret_cast<intptr_t>(relay + sizeof(code));
        DWORD protection;
        if (entry < INT32_MIN || entry > INT32_MAX || resume < INT32_MIN || resume > INT32_MAX ||
            skip < INT32_MIN || skip > INT32_MAX || !VirtualProtect(site, 7, PAGE_EXECUTE_READWRITE, &protection)) {
            FreeBuffer(relay);
            return;
        }
        const auto resumeOffset = static_cast<int32_t>(resume);
        const auto skipOffset = static_cast<int32_t>(skip);
        memcpy(code + 13, &resumeOffset, sizeof(resumeOffset));
        memcpy(code + 18, &skipOffset, sizeof(skipOffset));
        memcpy(relay, code, sizeof(code));
        FlushInstructionCache(GetCurrentProcess(), relay, sizeof(code));
        uint8_t jump[] = {0xE9, 0, 0, 0, 0, 0x90, 0x90};
        const auto entryOffset = static_cast<int32_t>(entry);
        memcpy(jump + 1, &entryOffset, sizeof(entryOffset));
        memcpy(site, jump, sizeof(jump));
        FlushInstructionCache(GetCurrentProcess(), site, sizeof(jump));
        VirtualProtect(site, sizeof(jump), protection, &protection);
    }

    void ResetIncheonStaticCollision()
    {
        AcquireSRWLockExclusive(&gFixedSceneryLock);
        gFixedScenery.clear();
        ReleaseSRWLockExclusive(&gFixedSceneryLock);
    }

    static void __fastcall HookFinalizeStreamedResource(void* resource)
    {
        if (resource || !IncheonSessionActive()) gFinalizeStreamedResource(resource);
    }

    using TeardownCollisionParts = void(__fastcall*)(uint8_t*, void*);
    using RemoveCollisionConstraints = void(__fastcall*)(uint8_t*);
    using RigidBodyDtor = void(__fastcall*)(uint8_t*);
    static TeardownCollisionParts gTeardownCollisionParts;
    static RemoveCollisionConstraints gRemoveCollisionConstraints;
    static RigidBodyDtor gRigidBodyDtor;

    static bool IsValidCollisionInstance(const uint8_t* instance)
    {
        if (!instance) return false;
        const auto readable = [](uintptr_t addr) -> bool {
            if (!addr) return true;
            if ((addr & 3) || addr < 0x10000ULL || addr >= 0x0000800000000000ULL) return false;
            MEMORY_BASIC_INFORMATION mbi{};
            return VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) &&
                mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
        };
        __try {
            const auto offset = *reinterpret_cast<const int64_t*>(instance + 0xA0);
            const auto count = *reinterpret_cast<const uint32_t*>(instance + 0x38);
            if (offset) {
                const uintptr_t addr = reinterpret_cast<uintptr_t>(instance + 0xA0) + static_cast<uintptr_t>(offset);
                if (count > 4096 || !readable(addr)) return false;
            }
            if (!readable(*reinterpret_cast<const uintptr_t*>(instance + 0xC0))) return false;
            if (!readable(*reinterpret_cast<const uintptr_t*>(instance + 0xC8))) return false;
            if (*reinterpret_cast<const uint32_t*>(instance + 0x58) & 2u) {
                const uintptr_t parent = *reinterpret_cast<const uintptr_t*>(instance + 0x00) & ~1ULL;
                const uintptr_t left = *reinterpret_cast<const uintptr_t*>(instance + 0x08);
                const uintptr_t right = *reinterpret_cast<const uintptr_t*>(instance + 0x10);
                if (!readable(parent) || !readable(left) || !readable(right)) return false;
            }
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static void __fastcall HookIncheonRigidBodyDtor(uint8_t* body)
    {
        if (body) {
            auto* instance = *reinterpret_cast<uint8_t**>(body + 0xA0);
            if (instance && !IsValidCollisionInstance(instance)) {
                static volatile LONG reported = 0;
                if (InterlockedIncrement(&reported) <= 8)
                    Log("incheon: detached evicted collision instance %p during RigidBody teardown", instance);
                *reinterpret_cast<void**>(body + 0xA0) = nullptr;
            }
        }
        gRigidBodyDtor(body);
    }

    static void __fastcall HookIncheonTeardownCollisionParts(uint8_t* instance, void* havokBody)
    {
        if (instance && !IsValidCollisionInstance(instance)) {
            static volatile LONG reported = 0;
            if (InterlockedIncrement(&reported) <= 8)
                Log("incheon: skipped tearing down evicted collision instance %p", instance);
            return;
        }
        gTeardownCollisionParts(instance, havokBody);
    }

    static void __fastcall HookIncheonRemoveConstraints(uint8_t* instance)
    {
        if (instance && !IsValidCollisionInstance(instance)) return;
        gRemoveCollisionConstraints(instance);
    }

    static void __fastcall HookIncheonRigidBodyShape(uint8_t* body, void* world, void* context, float dt)
    {
        if (IncheonSessionActive()) {
            const auto* owner = *reinterpret_cast<uint8_t**>(body + 0x28);
            // Fixed scenery keeps its installed Havok shape. The per-frame
            // fracture pass can interpret imported static hulls as breakable.
            if (owner && IsFixedScenery(body, *reinterpret_cast<const uint32_t*>(owner + 0x48)))
                return;
        }
        if (IncheonSessionActive() && !(*reinterpret_cast<uint32_t*>(body + 0x108) & 0x10008)) {
            const auto* instance = *reinterpret_cast<uint8_t**>(body + 0xA0);
            const auto shape = instance ? *reinterpret_cast<const uintptr_t*>(instance + 0xD0) : 0;
            MEMORY_BASIC_INFORMATION memory{};
            const bool unreadable = shape &&
                ((shape & 7) || !VirtualQuery(reinterpret_cast<const void*>(shape), &memory, sizeof(memory)) ||
                    memory.State != MEM_COMMIT || (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)));
            if (unreadable) {
                const auto* owner = *reinterpret_cast<uint8_t**>(body + 0x28);
                static unsigned reported;
                if (reported < 8) {
                    ++reported;
                    Log("incheon: skipped an invalid rigid-body shape update for %08X",
                        owner ? *reinterpret_cast<const uint32_t*>(owner + 0x48) : 0);
                }
                return;
            }
        }
        gUpdateRigidBodyShape(body, world, context, dt);
    }

    static bool RigidBodyPosePending(const uint8_t* body, size_t poseOffset)
    {
        const auto followBone = *reinterpret_cast<const int16_t*>(body + 0x1B8);
        const auto handle = *reinterpret_cast<uint8_t* const*>(body + 0x1A0);
        const auto animation = handle ? *reinterpret_cast<uint8_t**>(handle + 0x98) : nullptr;
        return followBone != -1 && animation && !*reinterpret_cast<void**>(animation + poseOffset);
    }

    static bool __fastcall HookIncheonKeyframe(uint8_t* body, void* position, void* rotation)
    {
        // A newly streamed prop can have its animation component before its rig is bound.
        // Treat that interval as an unavailable keyframe, like an unbound animation component.
        if (RigidBodyPosePending(body, 0x1E0)) {
            static bool reported;
            if (!reported) {
                reported = true;
                Log("incheon: skipped a rigid-body keyframe while its animation rig was streaming");
            }
            return false;
        }
        return gGetKeyframe(body, position, rotation);
    }

    static void __fastcall HookIncheonRigidBodyPose(uint8_t* body)
    {
        if (IncheonSessionActive()) {
            const auto* owner = *reinterpret_cast<uint8_t**>(body + 0x28);
            if (owner && IsFixedScenery(body, *reinterpret_cast<const uint32_t*>(owner + 0x48)))
                return;
        }
        const auto flags = *reinterpret_cast<const uint32_t*>(body + 0x108);
        const size_t poseOffset = flags & 0x2000 ? 0x1E0 : 0x1E8;
        if (RigidBodyPosePending(body, poseOffset)) {
            static bool reported;
            if (!reported) {
                reported = true;
                Log("incheon: deferred a rigid body bone update until its animation pose was ready");
            }
            return;
        }
        gUpdateRigidBodyPose(body);
    }

    using UpdateAttachmentPose = void(__fastcall*)(uint8_t*);
    static UpdateAttachmentPose gUpdateAttachmentPose;

    static void __fastcall HookIncheonAttachmentPose(uint8_t* attachment)
    {
        const auto handle = *reinterpret_cast<uint8_t**>(attachment + 0xE8);
        const auto creature = handle ? *reinterpret_cast<uint8_t**>(handle + 0x98) : nullptr;
        if (creature && !*reinterpret_cast<void**>(creature + 0x1E8)) {
            static bool reported;
            if (!reported) {
                reported = true;
                Log("incheon: deferred an attachment update until the parent pose was ready");
            }
            return;
        }
        gUpdateAttachmentPose(attachment);
    }

    using AttachEffect = uint32_t(__fastcall*)(uint8_t*, uint32_t, int, const qMatrix44*, void*);
    static AttachEffect gAttachEffect;
    bool IncheonSuppressAttachedEffect(void* object);

    static uint32_t __fastcall HookIncheonAttachEffect(uint8_t* fx, uint32_t effect, int joint,
        const qMatrix44* offset, void* overrides)
    {
        if (IncheonSuppressAttachedEffect(*reinterpret_cast<void**>(fx + 0x28))) return UINT32_MAX;
        const auto pose = *reinterpret_cast<uint8_t**>(fx + 0x60);
        if (joint != -1 && pose && !*reinterpret_cast<void**>(pose + 0xF8)) {
            static bool reported;
            if (!reported) {
                reported = true;
                Log("incheon: skipped a joint effect while its animation pose was streaming");
            }
            return UINT32_MAX;
        }
        return gAttachEffect(fx, effect, joint, offset, overrides);
    }

    using PoseWorld = void(__fastcall*)(uint8_t*, int, qMatrix44*);
    static PoseWorld gPoseWorld;

    static void __fastcall HookIncheonPoseWorld(uint8_t* pose, int joint, qMatrix44* out)
    {
        if (out && !*reinterpret_cast<void**>(pose + 0xF8)) {
            using SyncRoot = void(__fastcall*)(void*);
            static constexpr Func syncRoot = { "SkeletalPose::syncTransformToRoot", 0x1BE8F0, 0x1BE9F0,
                "48 89 5C 24 10 57 48 83 EC 20 48 8B B9 B0 00 00 00" };
            static const auto sync = reinterpret_cast<SyncRoot>(Resolve(syncRoot));
            if (sync) sync(pose);
            *out = *reinterpret_cast<const qMatrix44*>(pose + 0x10);
            static bool reported;
            if (!reported) {
                reported = true;
                Log("incheon: used the root transform for a bone query while its animation pose was streaming");
            }
            return;
        }
        gPoseWorld(pose, joint, out);
    }

    static void* __fastcall HookLookup(uint8_t* table, void* set, uint8_t* comp)
    {
        uint8_t* c = comp;
        if (!c && gGetProp && gResolveSet) {
            void* v = gGetProp(set, reinterpret_cast<void*>(Base() + kSymStreamedResource), 1);
            c = v ? gResolveSet(v) : nullptr;
        }
        if (c && table) {
            uint32_t entity = *reinterpret_cast<uint32_t*>(c + 0x20);
            if (gIncheonPlayerVisual && IncheonSessionActive() && entity == Hash32("PLAYER")) {
                using FindSet = void*(__fastcall*)(const qSymbol&);
                static const auto find = reinterpret_cast<FindSet>(Resolve(FindPropertySet));
                static const qSymbol patrolVisual{ Hash32("object-physical-character-SDMOD_IncheonPlayerVisual") };
                if (auto outfit = find ? find(patrolVisual) : nullptr) {
                    if (auto signature = gLookup(table, outfit, nullptr)) {
                        gIncheonVisualSignature = signature;
                        static bool logged;
                        if (!logged) {
                            logged = true;
                            Log("incheon: replacing the player render set with Wilcox");
                        }
                        return signature;
                    }
                }
            } else if (!IncheonSessionActive() && IsJasonModelEnabled() && entity == Hash32("PLAYER")) {
                using FindSet = void*(__fastcall*)(const qSymbol&);
                static const auto find = reinterpret_cast<FindSet>(Resolve(FindPropertySet));
                const char* setName = GetJasonPlayerPropSetName();
                if (find && setName && *setName) {
                    if (auto outfit = find(qSymbol{ Hash32(setName) })) {
                        if (auto signature = gLookup(table, outfit, nullptr)) {
                            RememberJasonSignature(signature);
                            static const char* lastLoggedSet = nullptr;
                            if (lastLoggedSet != setName) {
                                lastLoggedSet = setName;
                                Log("jason: replacing player render set with %s", setName);
                            }
                            return signature;
                        }
                    } else {
                        static const char* lastMissingSet = nullptr;
                        if (lastMissingSet != setName) {
                            lastMissingSet = setName;
                            Log("jason: PropertySet %s not loaded; keeping stock Wei", setName);
                        }
                    }
                }
            }
            uint32_t n = *reinterpret_cast<uint32_t*>(table + 0x3E0);
            // dump the component's four lists (qOffset64 at +0/+8/+0x10/+0x18 -> qPropertyList,
            // element count at list+0x28) so stock and mod sets can be compared
            if (gTraceSpawn) {
                char line[512]; size_t o = 0;
                o += sprintf_s(line + o, sizeof(line) - o, "TrueCrowd lookup: set %p entity %08X lists:", set, entity);
                for (int k = 0; k < 4; ++k) {
                    int64_t off = *reinterpret_cast<int64_t*>(c + k * 8);
                    uint8_t* lst = off ? c + k * 8 + off : nullptr;
                    uint32_t cnt = lst ? *reinterpret_cast<uint32_t*>(lst + 0x28) : 0;
                    o += sprintf_s(line + o, sizeof(line) - o, " [%d]=%u", k, cnt);
                }
                Log("%s", line);
            }
            for (uint32_t i = 0; i < n; ++i)
                if (*reinterpret_cast<uint32_t*>(table + 0x3E4 + i * 0x50C) == entity) return gLookup(table, set, comp);
            std::set<uint32_t> uids;
            for (uint32_t i = 0; i < n && i < 64; ++i) uids.insert(*reinterpret_cast<uint32_t*>(table + 0x3E4 + i * 0x50C));
            char list[1024] = {};
            size_t o = 0;
            for (auto u : uids) o += sprintf_s(list + o, sizeof(list) - o, "%08X ", u), o = o > 1000 ? 1000 : o;
            Log("TrueCrowd: set %p EntityType %08X matches none of %u definitions [%s]; spawn of this object skipped",
                set, entity, n, list);
            Log("  component %p words: %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X", c,
                ((uint32_t*)c)[0], ((uint32_t*)c)[1], ((uint32_t*)c)[2], ((uint32_t*)c)[3], ((uint32_t*)c)[4],
                ((uint32_t*)c)[5], ((uint32_t*)c)[6], ((uint32_t*)c)[7], ((uint32_t*)c)[8], ((uint32_t*)c)[9]);
            return nullptr;
        }
        return gLookup(table, set, comp);
    }

    using HavokEntityBatch = void(__fastcall*)(const uint8_t*, void* const*, int, unsigned);
    static HavokEntityBatch gHavokEntityBatch;

    static void __fastcall HookHavokEntityBatch(const uint8_t* world, void* const* entries,
        int count, unsigned flags)
    {
        // A locked world queues the original array for later. Filter only when
        // executing the batch synchronously, where the array is consumed here.
        if (IncheonSessionActive() && entries && count > 0 &&
            !*reinterpret_cast<const unsigned*>(world + 0xE8)) {
            int firstMissing = 0;
            while (firstMissing < count && entries[firstMissing]) ++firstMissing;
            if (firstMissing < count) {
                std::vector<void*> ready(entries, entries + firstMissing);
                for (int i = firstMissing + 1; i < count; ++i)
                    if (entries[i]) ready.push_back(entries[i]);
                static volatile LONG logged;
                if (InterlockedExchange(&logged, 1) == 0)
                    Log("incheon: skipped empty entries in a Havok entity batch");
                if (!ready.empty())
                    gHavokEntityBatch(world, ready.data(), static_cast<int>(ready.size()), flags);
                return;
            }
        }
        gHavokEntityBatch(world, entries, count, flags);
    }

    void InstallTrueCrowdGuard()
    {
        gGetProp = reinterpret_cast<GetProp_t>(Resolve(kGetPropSetProp));
        gResolveSet = reinterpret_cast<Resolve_t>(Resolve(kResolveSet));
        void* p = Resolve(kTrueCrowdLookup);
        if (p && MH_CreateHook(p, reinterpret_cast<void*>(&HookLookup), reinterpret_cast<void**>(&gLookup)) == MH_OK && MH_EnableHook(p) == MH_OK)
            Log("hooked %s (guard + diagnostics)", kTrueCrowdLookup.name);
        char settings[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
        const bool incheon = IncheonInstalled();
        gIncheonPlayerVisual = incheon && GetPrivateProfileIntA("incheon", "player_model", 1, settings);
        if (incheon) {
            static constexpr Func entityBatch{"Havok entity batch", 0, 0xD56B70,
                "45 85 C0 0F 8E E7 06 00 00 44 89 4C 24 20"};
            if (void* address = Resolve(entityBatch)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookHavokEntityBatch),
                    reinterpret_cast<void**>(&gHavokEntityBatch)) == MH_OK) {
                    if (MH_EnableHook(address) == MH_OK) Log("incheon: guarded Havok entity batches");
                    else MH_RemoveHook(address);
                }
            }
            InstallSceneVisibilityCast();
            InstallIncheonShapeCastDispatch({"Havok scene shape-cast dispatch", 0, 0xD6737F,
                "FF 94 C7 60 0C 00 00"}, false);
            InstallIncheonShapeCastDispatch({"Havok early-out scene shape-cast dispatch", 0, 0xD67569,
                "41 FF 94 C7 50 0C 00 00"}, true);
            InstallEmptyCollectionCheck();
            InstallMissingBodyResourceCheck({"Body activation collision class", 0, 0x592509,
                "83 B8 C8 00 00 00 02 75 19"}, 0x59252B);
            InstallMissingBodyResourceCheck({"Body refresh collision class", 0, 0x592313,
                "83 B8 C8 00 00 00 02 75 19"}, 0x592335);
            InstallMissingBodyResourceCheck({"Body deactivation collision class", 0, 0x592763,
                "83 B8 C8 00 00 00 02 75 1A"}, 0x592786);
            static constexpr Func rayLeaf{"Havok ray leaf callback", 0, 0x131CAD0,
                "48 89 5C 24 20 56 57 41 57 48 83 EC 20 48 0F BE"};
            if (void* address = Resolve(rayLeaf)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&CastIncheonRayLeaf),
                    reinterpret_cast<void**>(&gCastRayLeaf)) == MH_OK) {
                    if (MH_EnableHook(address) == MH_OK) Log("incheon: guarded the physics ray leaf callback");
                    else MH_RemoveHook(address);
                }
            }
            static constexpr Func rayLeafHits{"Havok ray hit-collection leaf callback", 0, 0xD30900,
                "48 89 5C 24 18 48 89 74 24 20 57 48 81 EC 80 00 00 00"};
            if (void* address = Resolve(rayLeafHits)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&CastIncheonRayLeafHits),
                    reinterpret_cast<void**>(&gCastRayLeafHits)) == MH_OK) {
                    if (MH_EnableHook(address) == MH_OK) Log("incheon: guarded the physics ray hit collection callback");
                    else MH_RemoveHook(address);
                }
            }
            static constexpr Func bodyPair{"Havok collision collection pair callback", 0, 0xD2DA20,
                "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57"};
            if (void* address = Resolve(bodyPair)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&ProcessIncheonBodyPair),
                    reinterpret_cast<void**>(&gProcessBodyPair)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func initConvex{"Havok convex contact initialization", 0, 0xDC7360,
                "4C 8B DC 49 89 5B 10 49 89 6B 18 56 57 41 56 48"};
            if (void* address = Resolve(initConvex)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&InitIncheonConvexContact),
                    reinterpret_cast<void**>(&gInitConvexContact)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func updateConvex{"Havok convex contact update", 0, 0xDC76A0,
                "4C 89 44 24 18 48 89 54 24 10 55 53 56 57 41 57"};
            if (void* address = Resolve(updateConvex)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&UpdateIncheonConvexContact),
                    reinterpret_cast<void**>(&gUpdateConvexContact)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func predictConvex{"Havok predictive convex contact", 0, 0xDBE380,
                "48 8B C4 4C 89 48 20 4C 89 40 18 55 48 8D A8 18 FB FF FF"};
            if (void* address = Resolve(predictConvex)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&PredictIncheonConvexContact),
                    reinterpret_cast<void**>(&gPredictConvexContact)) == MH_OK) {
                    if (MH_EnableHook(address) == MH_OK) Log("incheon: guarded predictive physics contacts");
                    else MH_RemoveHook(address);
                }
            }
            static constexpr Func separatingNormal{"Havok convex separating normal", 0, 0xD29E80,
                "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56"};
            if (void* address = Resolve(separatingNormal)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&IncheonConvexSeparatingNormal),
                    reinterpret_cast<void**>(&gConvexSeparatingNormal)) == MH_OK) {
                    if (MH_EnableHook(address) == MH_OK) Log("incheon: guarded separating physics contacts");
                    else MH_RemoveHook(address);
                }
            }
            static constexpr Func processConvex{"Havok convex pair job", 0, 0xCFB560,
                "48 8B C4 4C 89 48 20 4C 89 40 18 48 89 50 10 48 89 48 08"};
            if (void* address = Resolve(processConvex)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&ProcessIncheonConvexPair),
                    reinterpret_cast<void**>(&gProcessConvexPair)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func addAgent{"Havok add collision agent", 0, 0xD88790,
                "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57"};
            if (void* address = Resolve(addAgent)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&AddIncheonCollisionAgent),
                    reinterpret_cast<void**>(&gAddCollisionAgent)) == MH_OK) {
                    if (MH_EnableHook(address) == MH_OK) Log("incheon: guarded Havok collision agent creation");
                    else MH_RemoveHook(address);
                }
            }
            static constexpr Func stepPhysics{"Havok physics step with worker pool", 0, 0xD5C0A0,
                "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 0F 28"};
            if (void* address = Resolve(stepPhysics)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&StepIncheonPhysics),
                    reinterpret_cast<void**>(&gStepPhysics)) == MH_OK) {
                    if (MH_EnableHook(address) == MH_OK) Log("incheon: installed game-thread Havok job processing");
                    else MH_RemoveHook(address);
                }
            }
            static constexpr Func resourceHandle{"qResourceInventory::LinkHandle", 0, 0x1678E0,
                "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20"};
            if (void* address = Resolve(resourceHandle)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonResourceHandle),
                    reinterpret_cast<void**>(&gLinkResourceHandle)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func finalizeResource{"Streamed resource finalization", 0, 0x1C0870,
                "40 55 56 57 41 54 41 55 41 56 41 57 B8 50 10 00 00"};
            if (void* address = Resolve(finalizeResource)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookFinalizeStreamedResource),
                    reinterpret_cast<void**>(&gFinalizeStreamedResource)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func rigidBodyDtor{"RigidBody::~RigidBody", 0, 0x9D0F0,
                "48 89 4C 24 08 55 56 57 41 56 41 57 48 83 EC 50"};
            if (void* address = Resolve(rigidBodyDtor)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonRigidBodyDtor),
                    reinterpret_cast<void**>(&gRigidBodyDtor)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func teardownParts{"CollisionInstance::TeardownParts", 0, 0xB44A0,
                "48 89 6C 24 18 57 48 83 EC 30 48 8B 81 A0 00 00"};
            if (void* address = Resolve(teardownParts)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonTeardownCollisionParts),
                    reinterpret_cast<void**>(&gTeardownCollisionParts)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func removeConstraints{"CollisionInstance::RemoveConstraints", 0, 0xAFED0,
                "40 56 57 41 56 48 83 EC 30 48 C7 44 24 20 FE FF FF FF"};
            if (void* address = Resolve(removeConstraints)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonRemoveConstraints),
                    reinterpret_cast<void**>(&gRemoveCollisionConstraints)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func updateShape{"Rigid body shape update", 0, 0x47C9A0,
                "48 8B C4 48 89 48 08 55 41 54 41 55 41 56 41 57"};
            if (void* address = Resolve(updateShape)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonRigidBodyShape),
                    reinterpret_cast<void**>(&gUpdateRigidBodyShape)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func getKeyframe = { "RigidBodyComponent::GetKeyframe", 0, 0x466C50,
                "41 54 41 55 41 56 41 57 48 83 EC 78 4C 8B B1 A0 01 00 00" };
            if (void* address = Resolve(getKeyframe)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonKeyframe),
                    reinterpret_cast<void**>(&gGetKeyframe)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func updateRigidBodyPose = { "Rigid body animation pose update", 0, 0x480840,
                "40 55 56 57 48 8D AC 24 A0 FE FF FF 48 81 EC 60 02 00 00" };
            if (void* address = Resolve(updateRigidBodyPose)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonRigidBodyPose),
                    reinterpret_cast<void**>(&gUpdateRigidBodyPose)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func updateAttachment = { "Creature attachment pose update", 0, 0x3B2520,
                "40 57 48 81 EC F0 00 00 00 48 8D 54 24 20 48 8B F9" };
            if (void* address = Resolve(updateAttachment)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonAttachmentPose),
                    reinterpret_cast<void**>(&gUpdateAttachmentPose)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func attachEffect = { "FXSimComponent::AttachEffect", 0x1C78F0, 0x1C7950,
                "48 8B C4 55 41 56 41 57 48 8D 68 A9 48 81 EC F0 00 00 00" };
            if (void* address = Resolve(attachEffect)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonAttachEffect),
                    reinterpret_cast<void**>(&gAttachEffect)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
            static constexpr Func poseWorld = { "SkeletalPose::GetPositionWS", 0x1BBB90, 0x1BBCE0,
                "48 8B C4 48 89 58 08 48 89 70 10 57 48 81 EC C0 00 00 00" };
            if (void* address = Resolve(poseWorld)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonPoseWorld),
                    reinterpret_cast<void**>(&gPoseWorld)) == MH_OK && MH_EnableHook(address) != MH_OK)
                    MH_RemoveHook(address);
            }
        }
        if (gIncheonPlayerVisual || IsJasonModActive()) {
            static constexpr Func swap = { "StreamedResourceComponent::SwapResource", 0, 0x443760,
                "4C 8B DC 49 89 4B 08 41 57 48 83 EC 70 80 79" };
            if (void* address = Resolve(swap)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookIncheonSwap), reinterpret_cast<void**>(&gIncheonSwap)) == MH_OK &&
                    MH_EnableHook(address) != MH_OK) MH_RemoveHook(address);
            }
        }
    }

    using GetComp_t = uint8_t*(__fastcall*)(void*, uint32_t);
    using GetCompNext_t = uint8_t*(__fastcall*)(void*, uint32_t, uint32_t, uint8_t*);
    using SetMotion_t = void(__fastcall*)(uint8_t*, uint32_t);

    bool DisablePropCollision(void* simObject)
    {
        using SetCollisionLayer = void(__fastcall*)(uint8_t*, uint32_t, int, int, int);
        static const auto first = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        static const auto next = reinterpret_cast<GetCompNext_t>(Resolve(kGetComponentNext));
        static const auto setLayer = reinterpret_cast<SetCollisionLayer>(Resolve(kSetCollisionLayer));
        if (!simObject || !first || !next || !setLayer) return false;
        const uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kRigidBodyTypeUid);
        if (uid == 0xFFFFFFFFu) return false;
        uint8_t* body = first(simObject, uid);
        for (unsigned i = 0; body && i < 16; ++i, body = next(simObject, uid, 0, body))
            setLayer(body, 21, -1, -1, -1); // NO_COLLISION_LAYER
        return true;
    }

    void SyncIncheonBodyTransform(void* simObject, const qMatrix44& transform);

    bool AnchorIncheonProp(void* simObject, const qMatrix44& transform)
    {
        using SetTransform = void(__fastcall*)(void*, const qMatrix44*);
        using UpdateWorld = void(__fastcall*)(void*);
        using SetCollisionLayer = void(__fastcall*)(uint8_t*, uint32_t, int, int, int);
        static constexpr Func nodeTransform = { "TransformNodeComponent::SetWorldTransform", 0, 0x191440,
            "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00" };
        static constexpr Func updateWorldFn = { "TransformNodeComponent::UpdateWorldTransform", 0, 0x191CF0,
            "48 89 74 24 18 48 89 7C 24 20 55 48 8D AC 24 60" };
        static constexpr Func bodyTransform = { "RigidBody::SetTransform", 0, 0xB26D0,
            "40 53 48 83 EC 60 48 8B D9 48 8D 4C 24 20" };
        static const auto move = reinterpret_cast<SetTransform>(Resolve(nodeTransform));
        static const auto updateWorld = reinterpret_cast<UpdateWorld>(Resolve(updateWorldFn));
        static const auto moveBody = reinterpret_cast<SetTransform>(Resolve(bodyTransform));
        static const auto first = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        static const auto next = reinterpret_cast<GetCompNext_t>(Resolve(kGetComponentNext));
        static const auto motion = reinterpret_cast<SetMotion_t>(Resolve(kSetMotionType));
        static const auto layer = reinterpret_cast<SetCollisionLayer>(Resolve(kSetCollisionLayer));
        auto* node = simObject ? *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(simObject) + kSimObjectTransform) : nullptr;
        if (!move || !node) return false;

        // The shell and its Havok walls are separate objects. Keep a streamed
        // shell's donor body from moving the drawable or blocking its doorways.
        const uint32_t type = *reinterpret_cast<const uint32_t*>(Base() + kRigidBodyTypeUid);
        const auto owner = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(simObject) + 0x48);
        alignas(16) qMatrix44 restore = transform;
        bool bodyJustLocked = false;
        if (first && next && motion && layer && type != UINT32_MAX) {
            uint8_t* body = first(simObject, type);
            for (unsigned i = 0; body && i < 16; ++i, body = next(simObject, type, 0, body)) {
                auto& flags = *reinterpret_cast<uint32_t*>(body + 0x108);
                flags &= ~1u; // exempt anchored terrain/shells from active-region deflation
                if (IsFixedScenery(body, owner) && (flags & 0x3C0) == 0x40) continue;
                if (*reinterpret_cast<void**>(body + 0xA8)) {
                    if (moveBody) moveBody(body, &restore);
                    motion(body, 0x40);
                    layer(body, 21, -1, -1, -1); // NO_COLLISION_LAYER
                    if (moveBody) moveBody(body, &restore);
                    RegisterFixedScenery(body, owner);
                    bodyJustLocked = true;
                } else {
                    // Pre-configure uninflated donor bodies as fixed at the exact transform so
                    // active-region inflation can never spawn them as dynamic tumbling props.
                    flags = (flags & ~0x3C0u) | 0x40u;
                    if (moveBody) moveBody(body, &restore);
                }
            }
        }
        if (updateWorld) updateWorld(node);
        const auto& world = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
        float difference = 0.f;
        for (int row = 0; row < 4; ++row)
            for (int axis = 0; axis < 3; ++axis) {
                const auto delta = world.m[row][axis] - transform.m[row][axis];
                difference += delta < 0.f ? -delta : delta;
            }
        if (bodyJustLocked || !(difference < .015f)) {
            if (difference >= .10f && difference < 2.f) { // larger steps are followers such as the sky sphere
                static int driftLogs = 0;
                if (driftLogs++ < 16)
                    Log("incheon: snapped drifted anchor %08X (diff=%.2f pos=%.1f,%.1f,%.1f -> %.1f,%.1f,%.1f)",
                        owner, difference, world.m[3][0], world.m[3][1], world.m[3][2],
                        transform.m[3][0], transform.m[3][1], transform.m[3][2]);
            }
            move(node, &restore);
            if (updateWorld) updateWorld(node);
            SyncIncheonBodyTransform(simObject, restore);
        }
        return true;
    }

    bool ShowIncheonProp(void* object)
    {
        using SetHidden = void(__fastcall*)(uint8_t*, bool);
        static constexpr Func setHidden{"SceneObjectPropertiesComponent::SetHidden", 0, 0x4100,
            "4C 8B 49 68 88 91 D8 04 00 00 4D 85 C9"};
        static const auto show = reinterpret_cast<SetHidden>(Resolve(setHidden));
        static const auto component = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        if (!object || !show || !component) return false;
        const auto type = *reinterpret_cast<const uint32_t*>(Base() + 0x20212FC);
        auto* properties = type != UINT32_MAX ? component(object, type) : nullptr;
        if (!properties) return false;
        auto* drawable = *reinterpret_cast<void**>(properties + 0x68);
        if (!drawable) return false;
        if (*reinterpret_cast<const bool*>(properties + 0x4D8)) show(properties, false);
        return true;
    }

    bool HideIncheonProp(void* object)
    {
        using SetHidden = void(__fastcall*)(uint8_t*, bool);
        static constexpr Func setHidden{"SceneObjectPropertiesComponent::SetHidden", 0, 0x4100,
            "4C 8B 49 68 88 91 D8 04 00 00 4D 85 C9"};
        static const auto hide = reinterpret_cast<SetHidden>(Resolve(setHidden));
        static const auto component = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        if (!object || !hide || !component) return false;
        const auto type = *reinterpret_cast<const uint32_t*>(Base() + 0x20212FC);
        auto* properties = type != UINT32_MAX ? component(object, type) : nullptr;
        if (!properties) return false;
        auto* drawable = *reinterpret_cast<void**>(properties + 0x68);
        if (!drawable) return false;
        if (!*reinterpret_cast<const bool*>(properties + 0x4D8)) hide(properties, true);
        return true;
    }

    bool RetainIncheonCollision(void* simObject)
    {
        static const auto get = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        const uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kRigidBodyTypeUid);
        auto* body = get && uid != UINT32_MAX ? get(simObject, uid) : nullptr;
        if (!body) return false;
        // Custom fixed scenery can support actors across the island. Exempt it from
        // the active-region pass that otherwise deflates bodies outside the player radius.
        *reinterpret_cast<uint32_t*>(body + 0x108) &= ~1u;
        auto* havok = *reinterpret_cast<uint8_t**>(body + 0xA8);
        return havok != nullptr && *reinterpret_cast<void**>(havok + 0x10) != nullptr;
    }

    void SyncIncheonBodyTransform(void* simObject, const qMatrix44& transform)
    {
        static const auto first = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        static const auto next = reinterpret_cast<GetCompNext_t>(Resolve(kGetComponentNext));
        using SetTransform = void(__fastcall*)(void*, const qMatrix44*);
        static constexpr Func bodyTransform = { "RigidBody::SetTransform", 0, 0xB26D0,
            "40 53 48 83 EC 60 48 8B D9 48 8D 4C 24 20" };
        static const auto moveBody = reinterpret_cast<SetTransform>(Resolve(bodyTransform));
        const uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kRigidBodyTypeUid);
        if (!simObject || !first || !moveBody || uid == UINT32_MAX) return;
        alignas(16) qMatrix44 world = transform;
        uint8_t* body = first(simObject, uid);
        for (unsigned i = 0; body && i < 16; ++i, body = next ? next(simObject, uid, 0, body) : nullptr) {
            if (*reinterpret_cast<void**>(body + 0xA8) || *reinterpret_cast<void**>(body + 0x98))
                moveBody(body, &world);
        }
    }

    void LogIncheonLandingCollider(void* object)
    {
        static const auto get = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        const auto type = *reinterpret_cast<const uint32_t*>(Base() + kRigidBodyTypeUid);
        const auto* component = object && get && type != UINT32_MAX ? get(object, type) : nullptr;
        const auto* body = component ? *reinterpret_cast<uint8_t* const*>(component + 0xA8) : nullptr;
        const auto* physics = *reinterpret_cast<uint8_t* const*>(Base() + 0x216B2C8);
        Log("incheon: landing collider component %p body %p world %p active world %p shape %p flags %X",
            component, body, body ? *reinterpret_cast<void* const*>(body + 0x10) : nullptr,
            physics ? *reinterpret_cast<void* const*>(physics + 0xE8) : nullptr,
            body ? *reinterpret_cast<void* const*>(body + 0x20) : nullptr,
            component ? *reinterpret_cast<const uint32_t*>(component + 0x108) : 0u);
    }

    void* IncheonHavokBody(void* simObject)
    {
        static const auto get = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        const auto uid = *reinterpret_cast<const uint32_t*>(Base() + kRigidBodyTypeUid);
        auto* component = simObject && get && uid != UINT32_MAX ? get(simObject, uid) : nullptr;
        return component ? *reinterpret_cast<void**>(component + 0xA8) : nullptr;
    }

    bool FixIncheonCollision(void* simObject, const qMatrix44& transform)
    {
        static const auto first = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        static const auto next = reinterpret_cast<GetCompNext_t>(Resolve(kGetComponentNext));
        static const auto motion = reinterpret_cast<SetMotion_t>(Resolve(kSetMotionType));
        using SetTransform = void(__fastcall*)(void*, const qMatrix44*);
        using UpdateWorld = void(__fastcall*)(void*);
        static constexpr Func bodyTransform = { "RigidBody::SetTransform", 0, 0xB26D0,
            "40 53 48 83 EC 60 48 8B D9 48 8D 4C 24 20" };
        static constexpr Func nodeTransform = { "TransformNodeComponent::SetWorldTransform", 0, 0x191440,
            "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00" };
        static constexpr Func updateWorld = { "TransformNodeComponent::UpdateWorldTransform", 0, 0x191CF0,
            "48 89 74 24 18 48 89 7C 24 20 55 48 8D AC 24 60" };
        static const auto moveBody = reinterpret_cast<SetTransform>(Resolve(bodyTransform));
        static const auto moveNode = reinterpret_cast<SetTransform>(Resolve(nodeTransform));
        static const auto flushNode = reinterpret_cast<UpdateWorld>(Resolve(updateWorld));
        const uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kRigidBodyTypeUid);
        using Layer = void(__fastcall*)(uint8_t*, uint32_t, int, int, int);
        static const auto layer = reinterpret_cast<Layer>(Resolve(kSetCollisionLayer));
        if (!simObject || !first || !motion || !layer || uid == 0xFFFFFFFFu) return false;
        auto* body = first(simObject, uid);
        if (!body) return false;
        alignas(16) qMatrix44 world = transform;
        auto* node = *reinterpret_cast<void**>(static_cast<uint8_t*>(simObject) + kSimObjectTransform);
        if (moveNode && node) {
            moveNode(node, &world);
            if (flushNode) flushNode(node);
        }
        const uint32_t simUid = *reinterpret_cast<const uint32_t*>(static_cast<uint8_t*>(simObject) + 0x48);
        int fixedCount = 0;
        for (auto* rb = body; rb && fixedCount < 16; rb = next ? next(simObject, uid, 0, rb) : nullptr) {
            if (!*reinterpret_cast<void**>(rb + 0xA8) && *reinterpret_cast<void**>(rb + 0xA0)) {
                static constexpr Func inflate = { "RigidBodyComponent::Inflate", 0, 0x468E90,
                    "40 53 48 83 EC 20 8B 81 08 01 00 00 48 8B D9" };
                const auto create = reinterpret_cast<void(__fastcall*)(void*, bool)>(Resolve(inflate));
                if (create) create(rb, true);
            }
            if (!*reinterpret_cast<void**>(rb + 0xA8)) {
                if (fixedCount == 0) {
                    Log("incheon: terrain has a rigid-body component without an inflated collision shape");
                    return false;
                }
                continue;
            }
            motion(rb, 0x40);
            layer(rb, 9, -1, -1, -1); // TERRAIN_LAYER, including player and vehicle wheel queries
            *reinterpret_cast<uint32_t*>(rb + 0x108) &= ~1u; // ACTIVE_REGION_MGT
            if (moveBody) moveBody(rb, &world);
            RegisterFixedScenery(rb, simUid);
            ++fixedCount;
        }
        return fixedCount > 0;
    }

    // Same component constructor and SimObjectModifier sequence used by the stock
    // streamed scenery loader (GOG 0x45C130). The SimObject owns the component.
    bool AttachIncheonCover(void* object, const char* mesh)
    {
        static constexpr Func warehouseFn{"qResourceWarehouse::Instance", 0, 0x1740E0,
            "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 8B"};
        static constexpr Func inventoryFn{"qResourceWarehouse::GetInventory", 0, 0x170C00,
            "48 8B 41 58 4C 8B C1 48 85 C0 74 05 39 51 60 74"};
        static constexpr Func initHandleFn{"qResourceHandle::Init", 0, 0x1735F0,
            "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49"};
        static constexpr Func closeHandleFn{"qResourceHandle::Close", 0, 0x168000,
            "48 89 5C 24 08 57 48 83 EC 20 48 8B 79 10"};
        static constexpr Func allocFn{"qMalloc", 0, 0x187C90,
            "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30"};
        static constexpr Func coverFn{"DynamicCoverComponent::DynamicCoverComponent", 0, 0x449A40,
            "48 89 4C 24 08 55 56 57 48 83 EC 40 48 C7 44 24"};
        static constexpr Func beginFn{"SimObjectModifier::SimObjectModifier", 0, 0x18F210,
            "48 89 4C 24 08 48 83 EC 18 48 C7 04 24 FE FF FF"};
        static constexpr Func addFn{"SimObjectModifier::AttachComponent", 0, 0x9FB2B0,
            "48 8B 49 18 48 8B 01 48 FF 60 08"};
        static constexpr Func commitFn{"SimObjectModifier::Close", 0, 0x1902B0,
            "40 53 48 83 EC 20 80 79 01 00 48 8B D9"};
        static constexpr Func endFn{"SimObjectModifier::~SimObjectModifier", 0, 0x18FAC0,
            "48 89 4C 24 08 53 48 83 EC 30 48 C7 44 24 20 FE"};
        static const auto warehouse = reinterpret_cast<void*(__fastcall*)()>(Resolve(warehouseFn));
        static const auto inventory = reinterpret_cast<void*(__fastcall*)(void*, uint32_t)>(Resolve(inventoryFn));
        static const auto initHandle = reinterpret_cast<void(__fastcall*)(void*, uint32_t, uint32_t, void*)>(Resolve(initHandleFn));
        static const auto closeHandle = reinterpret_cast<void(__fastcall*)(void*)>(Resolve(closeHandleFn));
        static const auto allocate = reinterpret_cast<void*(__fastcall*)(size_t, const char*, unsigned)>(Resolve(allocFn));
        static const auto makeCover = reinterpret_cast<uint8_t*(__fastcall*)(void*, uint32_t)>(Resolve(coverFn));
        static const auto begin = reinterpret_cast<void(__fastcall*)(void*, void*, bool)>(Resolve(beginFn));
        static const auto add = reinterpret_cast<void(__fastcall*)(void*, void*, uint32_t)>(Resolve(addFn));
        using Finish = void(__fastcall*)(void*);
        static const auto commit = reinterpret_cast<Finish>(Resolve(commitFn));
        static const auto end = reinterpret_cast<Finish>(Resolve(endFn));
        if (!object || !warehouse || !inventory || !initHandle || !closeHandle || !allocate || !makeCover ||
            !begin || !add || !commit || !end) return false;

        constexpr uint32_t footprintType = 0xE5150EE3;
        char name[36];
        sprintf_s(name, "INCH_COVER_%s", mesh);
        const uint32_t uid = Hash32(name);
        auto* resources = inventory(warehouse(), footprintType);
        struct ResourceHandle {
            ResourceHandle* previous = this;
            ResourceHandle* next = this;
            void* resource = nullptr;
            uint64_t key = 0;
            void* inventoryNode = nullptr;
        } handle;
        if (!resources) return false;
        initHandle(&handle, footprintType, uid, resources);
        const bool loaded = handle.resource != nullptr;
        closeHandle(&handle);
        if (!loaded) {
            Log("incheon: cover footprint missing for %s (%08X)", mesh, uid);
            return false;
        }

        constexpr uint32_t coverComponentTypeRva = 0x2081690;
        static const auto getComponent = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        const auto componentType = *reinterpret_cast<const uint32_t*>(Base() + coverComponentTypeRva);
        if (getComponent && componentType != UINT32_MAX && getComponent(object, componentType)) return true;
        auto* storage = allocate(0x88, "Incheon DynamicCoverComponent", 0x800);
        if (!storage) return false;
        auto* cover = makeCover(storage, uid);
        alignas(8) uint8_t modifier[0x30]{};
        begin(modifier, object, true);
        add(modifier, cover, UINT32_MAX);
        commit(modifier);
        end(modifier);
        const auto corners = *reinterpret_cast<const uint32_t*>(cover + 0x78);
        Log("incheon: native cover %s registered (%u corners)", mesh, corners);
        return corners != 0;
    }

    int ActivatePhysics(void* simObject)
    {
        auto first = reinterpret_cast<GetComp_t>(Resolve(kGetComponent));
        auto next = reinterpret_cast<GetCompNext_t>(Resolve(kGetComponentNext));
        auto setMotion = reinterpret_cast<SetMotion_t>(Resolve(kSetMotionType));
        if (!simObject || !first || !next || !setMotion) return -1;
        uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kRigidBodyTypeUid);
        int n = 0;
        for (uint8_t* rb = first(simObject, uid); rb && n < 16; rb = next(simObject, uid, 0, rb), ++n) {
            uint32_t before = *reinterpret_cast<uint32_t*>(rb + 0x108) & 0x3C0;
            setMotion(rb, 0x100);
            setMotion(rb, 0x80);
            Log("physics: rigid body %p motion %03X -> simulated", rb, before);
        }
        static int quiet;
        if (!n && quiet++ < 3) Log("physics: object %p has no RigidBodyComponent yet (uid %08X); retrying", simObject, uid);
        return n;
    }
}
