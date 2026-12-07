// Per-weapon animation clip swaps (H2, spec: specs/ANIMATION.md section 6).
//
// mod.ini:
//   [clipswap]
//   item=mp40                                  ; [items] key of the weapon (default: first item)
//   animfile=Data\Mods\MP40\MP40_Anims.bin     ; AnimationResource chunks, streamed resident
//   animfile_type=11                           ; DataStreamer data type (11 = DATA_ANIMATION)
//   SMG_Stand_Reload=MP40_Stand_Reload         ; stock clip = mod clip (any number of lines)
//   SMG_Reload_Object=MP40_Reload_Object
//   SMG_Fire_Object=MP40_Fire_Object
//   npc_native.THG_QUIK_Idle=RIFLE_Stand_Idle  ; use an existing game clip for armed NPCs
//   incheon_player_native.Rifle_Stand_Idle=RIFLE_Stand_Idle ; use it for the Incheon player
//   drop_events_after.SMG_Stand_Reload=1.25    ; optional: drop the stock clip's event tracks
//                                              ; (audio) starting at or after this time (s)
//   Any number of rules: [clipswap] and [clipswap.<name>] sections. Extra keys:
//   when=lhd_vehicle                           ; rule applies to the driver / front passenger of
//                                              ; an LHD vehicle (vehlhd.cc) instead of an item
//   when=lhd_vehicle_object                    ; the LHD vehicle itself (mirrored door object
//                                              ; clips, front-hinged doors); needs vehlhd.cc to
//                                              ; call ClipSwapSetVehicleTest(bool(*)(uint8_t*))
//   suffix=_LHD + list=lhd_clips.txt           ; list file in the mod dir: one stock clip per line
//                                              ; -> <clip><suffix>, or `Stock=Target` lines
//
// How the engine plays a clip (GOG CL492282, [N] = read in the disassembly):
//  * AnimationTask::Begin(task, ActionContext* ctx)   0x310760 (vtable 0x1740198 slot 1) [N]:
//    task+0x18 = AnimationTrack, ctx+0x10 = the acting SimObject. It builds the blend nodes and
//    constructs the clip node with AnimationNode::AnimationNode(node, &track->mAnimationName
//    (+0x5C), playMode (+0x60), start (+0x40), end (+0x44)) 0x39CFA0, directly (0x3109BE,
//    0x310B6E) or through 0x3AC5C0 (call 0x3AC637). 0x39CFA0 is the only constructor.
//  * The node stores the name uid at node+0x44 and calls 0x3B9000, which binds the node's
//    SkeletalAnimation handle (node+0x98: +0x10 uid, +0x18 list node, +0x28 bound entry) with
//    0x3AAA40: lookup in the animation database (*0x23CE050)+0x58 (qTree by clip uid, tree node
//    at SkeletalAnimation+0x28, find = 0x16F000), link into entry+0x18 and entry+0x90 lists,
//    ++u16 entry+0xC0/+0xC2, ++u32 group+0xB8/+0xC0 (group = entry+0xA0 + *(i64*)(entry+0xA0)).
//    Then it streams the entry's AnimationGroup (group+0xAC name symbol, data type 0xB, or 0xF
//    when the flag at 0x23CE0D5 is set).
//  * SkeletalAnimation (bank entry, from the .abk): +0x40 clip uid, +0x58 qResourceHandle of the
//    AnimationResource (type 0x53F1685E, uid at +0xA8; handle+0x20 = owning entry; bound by
//    qResourceHandle::Init 0x1735F0 with the AnimationInventory, cached at 0x23B59A8, else
//    GetInventory(0x1740E0(), type) 0x170C00, exactly like the group init at 0x3AB350),
//    +0xA0 qOffset -> AnimationGroup, +0xB0 qOffset -> event TrackGroup (count +0x10, qOffset
//    array +0x18; track start time at track+0x30).
//
// What this file does (stock data is never written):
//  1. Hook AnimationTask::Begin (and AnimationTask::RebuildNodes 0x310040, which re-creates the
//     node after a blend-tree prune; ctx = task+0x28): if ctx's SimObject is the mod weapon (its InventoryItemComponent
//     +0x68 == the mod item) or a character with the mod item equipped (the game's own
//     InventoryIsItemEquipped check 0x283440 called on a stack condition), mark this thread.
//  2. Hook the AnimationNode constructor: while marked, a stock clip name in the table is passed
//     as the mod clip name instead (pointer to a loader-owned uid; the node is per instance).
//  3. Hook the SkeletalAnimation handle bind 0x3AAA40: a mod clip uid binds to a loader-owned
//     copy of the stock bank entry (same group, same events unless filtered, its resource handle
//     re-initialised to the mod AnimationResource), with the same list/refcount steps as 0x3AAA40.
//  4. Stream `animfile` once (first Begin call, game thread) so the mod AnimationResources are
//     in the AnimationInventory; the copied entry's handle binds when they arrive.
#include "engine.hh"
#include "content.hh"
#include "npcspawn.hh"
#include "log.hh"
#include "mods.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <algorithm>
#include <malloc.h>
#include <string.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <stdio.h>

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s); // content.cc (qStringHash32, case-sensitive)

    // hooked
    static constexpr Func kTaskBegin = { "AnimationTask::Begin", 0, 0x310760, "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D" };
    // AnimationTask::RebuildNodes(task, animation component): re-creates the clip node when the
    // blend tree was pruned (callers 0x312A87, 0x31074A); task+0x28 = the ActionContext [N]
    static constexpr Func kTaskRebuild = { "AnimationTask::RebuildNodes", 0, 0x310040, "40 55 56 57 48 83 EC 50 48 C7 44 24 40 FE FF FF" };
    static constexpr Func kNodeCtor = { "AnimationNode::AnimationNode", 0, 0x39CFA0, "48 89 4C 24 08 56 57 41 56 48 83 EC 40 48 C7 44" };
    static constexpr Func kSkelBind = { "SkeletalAnimationHandle::Bind", 0, 0x3AAA40, "48 89 5C 24 08 57 48 83 EC 20 8B 51 10 33 DB 48" };
    // called
    static constexpr Func kTreeFind = { "qTree::Find(uid)", 0, 0x16F000, "4C 8D 49 20 48 8B C1 49 3B C9 74 47 44 8B 40 18" };
    static constexpr Func kHandleInit = { "qResourceHandle::Init", 0, 0x1735F0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49" };
    static constexpr Func kWarehouse = { "qResourceWarehouse::Instance", 0, 0x1740E0, "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 8B" };
    static constexpr Func kGetInventory = { "qResourceWarehouse::GetInventory", 0, 0x170C00, "48 8B 41 58 4C 8B C1 48 85 C0 74 05 39 51 60 74" };
    static constexpr Func kGetCompA = { "SimObject::GetComponentOfType (0x52BE30)", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45" };
    static constexpr Func kGetCompB = { "SimObject::GetComponentOfType (0x190A60)", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C" };
    // InventoryIsItemEquipped::Check (alias.cc may already have detoured it; calling through the
    // detour is fine: we ask for the mod item itself)
    static constexpr uint32_t kItemEquippedRva = 0x283440;
    static constexpr const char* kItemEquippedBytes = "40 53 48 83 EC 20 48 8B D9 48 8B 4A 10 48";

    static constexpr uint32_t kAnimDatabase = 0x23CE050;    // AnimationDatabase* (global)
    static constexpr uint32_t kAnimInventoryCache = 0x23B59A8;
    static constexpr uint32_t kItemComponentType = 0x20871CC; // u32 component type id
    static constexpr uint32_t kRTypeAnimation = 0x53F1685E;
    static constexpr size_t kEntryCopy = 0xF8;  // stock entries are followed by their TrackGroup at +0xF8
    static constexpr size_t kTrackGroupCopy = 0x40;

    using Begin_t = uintptr_t(__fastcall*)(uint8_t* task, uint8_t* ctx);
    using Ctor_t = void*(__fastcall*)(void* node, const uint32_t* name, uint32_t mode, float start, float end);
    using Bind_t = void(__fastcall*)(uint8_t* handle);
    using TreeFind_t = uint8_t*(__fastcall*)(void* tree, uint32_t uid);
    using HandleInit_t = void(__fastcall*)(void* handle, uint32_t type, uint32_t uid, void* inventory);
    using Warehouse_t = void*(__fastcall*)();
    using GetInventory_t = void*(__fastcall*)(void* warehouse, uint32_t type);
    using GetComp_t = uint8_t*(__fastcall*)(uint8_t* simobject, uint32_t type);
    using Check_t = bool(__fastcall*)(uint8_t* cond, uint8_t* ctx);
    using QueueStream_t = bool(__fastcall*)(StreamHandle&, const char*, int, int, int, void*, void*);

    static Begin_t gBegin, gRebuild;
    static Ctor_t gCtor;
    static Bind_t gBind;
    static TreeFind_t gTreeFind;
    static HandleInit_t gHandleInit;
    static Warehouse_t gWarehouse;
    static GetInventory_t gGetInventory;
    static GetComp_t gGetCompA, gGetCompB;
    static Check_t gItemEquipped;

    struct Swap
    {
        std::string fromName, toName;
        uint32_t from = 0, to = 0;
        float dropAfter = -1.0f;   // < 0: keep every event track
        uint8_t* entry = nullptr;  // loader-owned bank entry for `to`
        bool failed = false, logged = false, sceneOnly = false;
    };

    struct NativeSwap
    {
        uint32_t from, to;
        bool incheonPlayer;
        LONG recorded = 0;
    };
    bool VehLhdIsFrontOccupant(uint8_t* so); // vehlhd.cc

    // when=lhd_vehicle_object needs "is this SimObject a registered LHD vehicle"; vehlhd.cc owns
    // that registry and hands the test over with ClipSwapSetVehicleTest (no link dependency).
    using VehicleTest_t = bool (*)(uint8_t* so, uint32_t mod, uint32_t propertySet);
    static VehicleTest_t gVehicleTest;
    void ClipSwapSetVehicleTest(VehicleTest_t f) { gVehicleTest = f; }

    struct Rule
    {
        std::string mod, section, itemKey;
        int item = 0;
        uint32_t modUid = 0;
        uint32_t propertySet = 0;
        bool lhd = false;          // when=lhd_vehicle: driver / front passenger of an LHD vehicle
        bool lhdObject = false;    // when=lhd_vehicle_object: the LHD vehicle itself (door object clips)
        std::string animfile;
        int animType = 11;
        bool queued = false;
        std::vector<Swap> swaps;
        std::vector<NativeSwap> nativeSwaps;
    };
    static std::vector<Rule> gRules;
    static std::unordered_map<uint32_t, Swap*> gByTo; // mod clip uid -> swap (built after install)
    static thread_local uint8_t* tContext = nullptr;
    static CRITICAL_SECTION gLock;

    static uint32_t HashUpper(const std::string& s)
    {
        std::string u = s;
        for (auto& c : u) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        return Hash32(u.c_str());
    }

    // ---- actor test -------------------------------------------------------------------------
    // The SimObject's own InventoryItemComponent item (same component lookup as 0x28C21F..277).
    static int ItemOfSimObject(uint8_t* so)
    {
        if (!so) return -1;
        uint16_t f = *reinterpret_cast<uint16_t*>(so + 0x4C);
        if ((f >> 14) & 1 || (f >> 15) & 1) return -1;
        uint8_t* comp = nullptr;
        if ((f >> 13) & 1) {
            uint8_t* tbl = *reinterpret_cast<uint8_t**>(so + 0x68);
            comp = tbl ? *reinterpret_cast<uint8_t**>(tbl + 0xB0) : nullptr;
        } else {
            uint32_t type = *reinterpret_cast<uint32_t*>(Base() + kItemComponentType);
            GetComp_t get = ((f >> 12) & 1) ? gGetCompA : gGetCompB;
            comp = get ? get(so, type) : nullptr;
        }
        return comp ? *reinterpret_cast<int*>(comp + 0x68) : -1;
    }

    int AnimationInventoryItem(void* object)
    {
        return ItemOfSimObject(static_cast<uint8_t*>(object));
    }

    static Rule* RuleFor(uint8_t* ctx, uint32_t clip)
    {
        if (!ctx) return nullptr;
        uint8_t* so = *reinterpret_cast<uint8_t**>(ctx + 0x10);
        if (!so) return nullptr;
        int self = -2;
        for (auto& r : gRules) {
            const auto matches = [clip](const auto& swap) { return swap.from == clip; };
            if (std::none_of(r.swaps.begin(), r.swaps.end(), matches) &&
                std::none_of(r.nativeSwaps.begin(), r.nativeSwaps.end(), matches))
                continue;
            if (r.lhd) {
                if (VehLhdIsFrontOccupant(so)) return &r;
                continue;
            }
            if (r.lhdObject) {
                if (gVehicleTest && gVehicleTest(so, r.modUid, r.propertySet)) return &r;
                continue;
            }
            if (self == -2) self = ItemOfSimObject(so);
            if (self == r.item) return &r; // the weapon object itself (object clips)
            if (gItemEquipped) {
                alignas(16) uint8_t cond[0x80] = {};
                *reinterpret_cast<int*>(cond + 0x18) = r.item; // the check reads only cond+0x18
                if (gItemEquipped(cond, ctx)) return &r;      // a character holding the weapon
            }
        }
        return nullptr;
    }

    // ---- loader-owned bank entry ---------------------------------------------------------------
    static void Rebase(uint8_t* copy, const uint8_t* src, size_t off)
    {
        int64_t v = *reinterpret_cast<const int64_t*>(src + off);
        if (!v) return;
        const uint8_t* target = src + off + v;
        *reinterpret_cast<int64_t*>(copy + off) = target - (copy + off);
    }
    static void ListInit(uint8_t* head)
    {
        reinterpret_cast<void**>(head)[0] = head;
        reinterpret_cast<void**>(head)[1] = head;
    }

    static uint8_t* FindEntry(uint32_t uid)
    {
        uint8_t* db = *reinterpret_cast<uint8_t**>(Base() + kAnimDatabase);
        if (!db || !gTreeFind) return nullptr;
        uint8_t* node = gTreeFind(db + 0x58, uid);
        return node ? node - 0x28 : nullptr;
    }

    const uint8_t* IncheonStockAnimationBinding(uint32_t clip)
    {
        const auto* entry = FindEntry(clip);
        const auto* resource = entry ? *reinterpret_cast<uint8_t* const*>(entry + 0x68) : nullptr;
        if (!resource || *reinterpret_cast<const uint32_t*>(resource + 0x18) != clip) return nullptr;
        return *reinterpret_cast<uint8_t* const*>(resource + 0x60);
    }

    // A copy of the TrackGroup without the tracks that start at or after `after`.
    static uint8_t* FilteredEvents(const uint8_t* tg, float after, int* kept, int* total)
    {
        uint32_t raw = *reinterpret_cast<const uint32_t*>(tg + 0x10);
        uint32_t n = raw & 0x7FFFFFFF;
        int64_t ao = *reinterpret_cast<const int64_t*>(tg + 0x18);
        const uint8_t* arr = ao ? tg + 0x18 + ao : nullptr;
        auto* copy = static_cast<uint8_t*>(_aligned_malloc(kTrackGroupCopy + 8 * (n + 1), 16));
        memcpy(copy, tg, kTrackGroupCopy);
        uint8_t* outArr = copy + kTrackGroupCopy;
        uint32_t k = 0;
        for (uint32_t i = 0; arr && i < n; ++i) {
            const uint8_t* slot = arr + 8 * i;
            int64_t r = *reinterpret_cast<const int64_t*>(slot);
            if (!r) continue;
            const uint8_t* track = slot + r;
            float t0 = *reinterpret_cast<const float*>(track + 0x30);
            if (t0 >= after) continue;
            uint8_t* dst = outArr + 8 * k++;
            *reinterpret_cast<int64_t*>(dst) = track - dst;
        }
        *reinterpret_cast<uint32_t*>(copy + 0x10) = (raw & 0x80000000u) | k;
        *reinterpret_cast<int64_t*>(copy + 0x18) = k ? outArr - (copy + 0x18) : 0;
        *kept = static_cast<int>(k);
        *total = static_cast<int>(n);
        return copy;
    }

    static void* AnimInventory()
    {
        void* inv = *reinterpret_cast<void**>(Base() + kAnimInventoryCache);
        if (!inv && gWarehouse && gGetInventory) inv = gGetInventory(gWarehouse(), kRTypeAnimation);
        return inv;
    }

    static bool Prepare(const Rule& r, Swap& s)
    {
        if (s.entry) return true;
        if (s.failed) return false;
        EnterCriticalSection(&gLock);
        if (!s.entry && !s.failed) {
            uint8_t* stock = FindEntry(s.from);
            void* inv = AnimInventory();
            if (!stock || !inv || !gHandleInit) {
                // bank not loaded yet: try again on the next play, but log once
                if (!s.logged) Log("[%s] clipswap %s: stock bank entry %s (inventory %s); not swapped yet", r.mod.c_str(), s.fromName.c_str(), stock ? "found" : "not loaded", inv ? "ok" : "missing");
                s.logged = true;
            } else {
                auto* e = static_cast<uint8_t*>(_aligned_malloc(0x100, 16));
                memset(e, 0, 0x100);
                memcpy(e, stock, kEntryCopy);
                Rebase(e, stock, 0xA0); // -> the stock AnimationGroup (same group streaming)
                Rebase(e, stock, 0xB0); // -> the stock event tracks
                memset(e + 0x18, 0, 0x40);              // runtime: handle list, tree node
                ListInit(e + 0x18);
                *reinterpret_cast<uint32_t*>(e + 0x40) = s.to; // clip name uid (not in the DB tree)
                memset(e + 0x58, 0, 0x28);              // resource handle: fresh
                ListInit(e + 0x58);
                *reinterpret_cast<uint8_t**>(e + 0x58 + 0x20) = e; // owner, as the group init does
                ListInit(e + 0x90);                     // bound node handles
                *reinterpret_cast<uint32_t*>(e + 0xA8) = s.to;     // AnimationResource uid
                *reinterpret_cast<uint16_t*>(e + 0xC0) = 0;
                *reinterpret_cast<uint16_t*>(e + 0xC2) = 0;
                if (s.dropAfter >= 0.0f) {
                    int64_t tgo = *reinterpret_cast<int64_t*>(stock + 0xB0);
                    if (tgo) {
                        int kept = 0, total = 0;
                        uint8_t* tg = FilteredEvents(stock + 0xB0 + tgo, s.dropAfter, &kept, &total);
                        *reinterpret_cast<int64_t*>(e + 0xB0) = tg - (e + 0xB0);
                        Log("[%s] clipswap %s: kept %d of %d event tracks (start < %.3f s)", r.mod.c_str(), s.toName.c_str(), kept, total, s.dropAfter);
                    }
                }
                gHandleInit(e + 0x58, kRTypeAnimation, s.to, inv);
                s.entry = e;
                Log("[%s] clipswap %s (%08X) -> %s (%08X): bank entry copied from %p", r.mod.c_str(), s.fromName.c_str(), s.from, s.toName.c_str(), s.to, stock);
            }
        }
        LeaveCriticalSection(&gLock);
        return s.entry != nullptr;
    }

    // The steps of 0x3AAA40 for a found entry, with our entry.
    static void BindTo(uint8_t* h, uint8_t* e)
    {
        uint8_t* n = h + 0x18;
        if (*reinterpret_cast<uint8_t**>(h + 0x28)) {
            auto prev = reinterpret_cast<uint8_t**>(n)[0];
            auto next = reinterpret_cast<uint8_t**>(n)[1];
            reinterpret_cast<uint8_t**>(prev)[1] = next;
            reinterpret_cast<uint8_t**>(next)[0] = prev;
            ListInit(n);
        }
        *reinterpret_cast<uint8_t**>(h + 0x28) = e;
        uint8_t* head = e + 0x18;
        uint8_t* tail = reinterpret_cast<uint8_t**>(head)[0];
        reinterpret_cast<uint8_t**>(tail)[1] = n;
        reinterpret_cast<uint8_t**>(n)[0] = tail;
        reinterpret_cast<uint8_t**>(n)[1] = head;
        reinterpret_cast<uint8_t**>(head)[0] = n;
        uint8_t* head2 = e + 0x90;
        uint8_t* tail2 = reinterpret_cast<uint8_t**>(head2)[0];
        reinterpret_cast<uint8_t**>(tail2)[1] = h;
        reinterpret_cast<uint8_t**>(h)[0] = tail2;
        reinterpret_cast<uint8_t**>(h)[1] = head2;
        reinterpret_cast<uint8_t**>(head2)[0] = h;
        ++*reinterpret_cast<uint16_t*>(e + 0xC0);
        ++*reinterpret_cast<uint16_t*>(e + 0xC2);
        int64_t go = *reinterpret_cast<int64_t*>(e + 0xA0);
        if (go) {
            uint8_t* g = e + 0xA0 + go;
            ++*reinterpret_cast<uint32_t*>(g + 0xB8);
            ++*reinterpret_cast<uint32_t*>(g + 0xC0);
        }
    }

    // ---- streaming of the mod clip file ----------------------------------------------------------
    static void QueueAnimFiles()
    {
        static bool done;
        if (done) return;
        done = true;
        auto queue = reinterpret_cast<QueueStream_t>(Resolve(QueueStream));
        for (auto& r : gRules) {
            if (r.animfile.empty() || r.queued) continue;
            r.queued = true;
            if (!queue) { Log("[%s] clipswap: DataStreamer::QueueStream unavailable, %s not streamed", r.mod.c_str(), r.animfile.c_str()); continue; }
            auto* h = new StreamHandle(); // resident for the process lifetime
            bool ok = queue(*h, r.animfile.c_str(), r.animType, 0x2000, 1 /* FIXED */, nullptr, nullptr);
            Log("[%s] clipswap: stream %s (data type %d): %s", r.mod.c_str(), r.animfile.c_str(), r.animType, ok ? "queued" : "FAILED");
        }
    }

    // ---- hooks -------------------------------------------------------------------------------------
    static uintptr_t __fastcall HookBegin(uint8_t* task, uint8_t* ctx)
    {
        QueueAnimFiles();
        uint8_t* prev = tContext;
        tContext = ctx;
        uintptr_t r = gBegin(task, ctx);
        tContext = prev;
        return r;
    }

    static uintptr_t __fastcall HookRebuild(uint8_t* task, uint8_t* comp)
    {
        uint8_t* prev = tContext;
        tContext = task ? *reinterpret_cast<uint8_t**>(task + 0x28) : nullptr;
        uintptr_t r = gRebuild(task, comp);
        tContext = prev;
        return r;
    }

    static void* __fastcall HookCtor(void* node, const uint32_t* name, uint32_t mode, float start, float end)
    {
        // The native rifle and SMG reload clips also drive the ported weapons.
        if (tContext && name && (*name == 0x284E183E || *name == 0xBCF17D88))
            ReportIncheonReload(*reinterpret_cast<void**>(tContext + 0x10));
        Rule* rule = name ? RuleFor(tContext, *name) : nullptr;
        if (rule) {
            if (!rule->nativeSwaps.empty()) {
                auto* actor = *reinterpret_cast<uint8_t**>(tContext + 0x10);
                auto* player = *reinterpret_cast<uint8_t**>(Base() + kLocalPlayer);
                if (ItemOfSimObject(actor) != rule->item) {
                    for (auto& swap : rule->nativeSwaps) {
                        if (swap.incheonPlayer ? (actor != player || !IncheonSessionActive()) : actor == player) continue;
                        // Keep the live bank entry and its native attachment tracks.
                        if (*name == swap.from && FindEntry(swap.to)) {
                            if (InterlockedCompareExchange(&swap.recorded, 1, 0) == 0)
                                Log("[%s] using native %s clip %08X -> %08X for %s", rule->mod.c_str(),
                                    swap.incheonPlayer ? "Incheon player" : "NPC", swap.from, swap.to, rule->itemKey.c_str());
                            const float useEnd = swap.from != swap.to ? -1.0f : end;
                            return gCtor(node, &swap.to, mode, start, useEnd);
                        }
                    }
                }
            }
            const bool useNativeCombat = IncheonSessionActive() &&
                (rule->itemKey == "incheon_kar98" || rule->itemKey == "incheon_thompson" || rule->itemKey == "mp40");
            for (auto& s : rule->swaps) {
                if (s.sceneOnly) continue;
                if (useNativeCombat && (s.fromName.rfind("RIFLE_Aim_", 0) == 0 || s.fromName == "SMG_Fire_Object"))
                    continue;
                if (*name == s.from && Prepare(*rule, s)) {
                    name = &s.to;
                    if (s.fromName == "RIFLE_Stand_Tired" && end > 0.f) end = -1.f;
                    if (rule->lhd || rule->lhdObject) { // LHD diagnostics: which clips play (first 300)
                        static volatile LONG n;
                        if (InterlockedIncrement(&n) <= 300) Log("[%s] clipswap lhd: %s -> %s", rule->mod.c_str(), s.fromName.c_str(), s.toName.c_str());
                    }
                    break;
                }
            }
        }
        return gCtor(node, name, mode, start, end);
    }

    static void __fastcall HookBind(uint8_t* h)
    {
        uint32_t uid = *reinterpret_cast<uint32_t*>(h + 0x10);
        auto it = gByTo.find(uid);
        if (it != gByTo.end() && it->second->entry) { BindTo(h, it->second->entry); return; }
        gBind(h);
    }

    // ---- install -----------------------------------------------------------------------------------
    static std::string Ini(const char* file, const char* sec, const char* key)
    {
        char buf[512];
        GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), file);
        return buf;
    }

    static void AddSwap(Rule& r, const Mod& m, const char* full, const std::string& sec, const std::string& k, const std::string& v, bool sceneOnly = false)
    {
        Swap s;
        s.sceneOnly = sceneOnly;
        s.fromName = k;
        s.toName = v;
        s.from = HashUpper(k);
        s.to = HashUpper(v);
        std::string d = Ini(full, sec.c_str(), ("drop_events_after." + k).c_str());
        if (!d.empty()) s.dropAfter = static_cast<float>(atof(d.c_str()));
        r.swaps.push_back(s);
        (void)m;
    }

    static std::string Trim(std::string v)
    {
        while (!v.empty() && (v.back() == ' ' || v.back() == '\r' || v.back() == '\n' || v.back() == '\t')) v.pop_back();
        size_t i = 0;
        while (i < v.size() && (v[i] == ' ' || v[i] == '\t')) ++i;
        return v.substr(i);
    }

    // [clipswap] / [clipswap.<name>]:
    //   when=item (default) + item=<[items] key>  |  when=lhd_vehicle
    //   animfile=, animfile_type=, <StockClip>=<ModClip> lines, drop_events_after.<StockClip>=t
    //   suffix=_LHD + list=<file in the mod dir>: one stock clip per line (';' comments),
    //   mapped to <clip><suffix>, or `Stock=Target` lines for explicit targets
    static void LoadRule(const Mod& m, const char* full, const std::string& sec)
    {
        std::vector<char> keys(65536);
        DWORD n = GetPrivateProfileSectionA(sec.c_str(), keys.data(), static_cast<DWORD>(keys.size()), full);
        if (!n) return;
        Rule r;
        r.mod = m.id;
        r.modUid = Hash32(m.id.c_str());
        r.section = sec;
        std::string when = Ini(full, sec.c_str(), "when");
        r.lhd = (when == "lhd_vehicle");
        r.lhdObject = (when == "lhd_vehicle_object");
        const auto propertySet = Ini(full, sec.c_str(), "propertyset");
        if (r.lhdObject && !propertySet.empty()) r.propertySet = Hash32(propertySet.c_str());
        if (r.lhdObject) Log("[%s] [%s]: when=lhd_vehicle_object (inactive until vehlhd.cc calls ClipSwapSetVehicleTest)", m.id.c_str(), sec.c_str());
        if (!r.lhd && !r.lhdObject) {
            if (!when.empty() && when != "item") { Log("[%s] [%s]: unknown when=%s; rule skipped", m.id.c_str(), sec.c_str(), when.c_str()); return; }
            r.itemKey = Ini(full, sec.c_str(), "item");
            if (r.itemKey.empty() && !m.items.empty()) r.itemKey = m.items[0].key;
            for (auto& it : m.items) if (it.key == r.itemKey) r.item = it.index;
            if (r.item <= 0) { Log("[%s] [%s]: item '%s' has no assigned slot; rule skipped", m.id.c_str(), sec.c_str(), r.itemKey.c_str()); return; }
        }
        r.animfile = Ini(full, sec.c_str(), "animfile");
        std::string t = Ini(full, sec.c_str(), "animfile_type");
        if (!t.empty()) r.animType = atoi(t.c_str());
        for (const char* p = keys.data(); *p; p += strlen(p) + 1) {
            std::string line = p;
            size_t eq = line.find('=');
            if (eq == std::string::npos || line[0] == ';') continue;
            std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
            if (k == "item" || k == "when" || k == "animfile" || k == "animfile_type" || k == "suffix" || k == "list" || k.rfind("drop_events_after.", 0) == 0) continue;
            constexpr char npcPrefix[] = "npc_native.";
            constexpr char playerPrefix[] = "incheon_player_native.";
            const bool nativePlayer = k.rfind(playerPrefix, 0) == 0;
            if (nativePlayer || k.rfind(npcPrefix, 0) == 0) {
                auto from = k.substr(nativePlayer ? sizeof(playerPrefix) - 1 : sizeof(npcPrefix) - 1);
                if (!r.lhd && !r.lhdObject && !from.empty() && !v.empty()) {
                    r.nativeSwaps.push_back({HashUpper(from), HashUpper(v), nativePlayer});
                    Log("[%s] native %s clip %s -> %s for %s", m.id.c_str(), nativePlayer ? "Incheon player" : "NPC", from.c_str(), v.c_str(), r.itemKey.c_str());
                }
                continue;
            }
            constexpr char scenePrefix[] = "scene.";
            const bool sceneOnly = k.rfind(scenePrefix, 0) == 0;
            AddSwap(r, m, full, sec, sceneOnly ? k.substr(sizeof(scenePrefix) - 1) : k, v, sceneOnly);
        }
        std::string list = Ini(full, sec.c_str(), "list"), suffix = Ini(full, sec.c_str(), "suffix");
        if (!list.empty()) {
            std::string path = m.dir + "\\" + list;
            FILE* f = fopen(path.c_str(), "rb");
            if (!f) { Log("[%s] [%s]: list %s not found", m.id.c_str(), sec.c_str(), path.c_str()); }
            else {
                char buf[512];
                while (fgets(buf, sizeof(buf), f)) {
                    std::string l = Trim(buf);
                    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
                    l = Trim(l);
                    if (l.empty() || l[0] == ';' || l[0] == '#') continue;
                    size_t e = l.find('=');
                    if (e != std::string::npos) AddSwap(r, m, full, sec, Trim(l.substr(0, e)), Trim(l.substr(e + 1)));
                    else if (!suffix.empty()) AddSwap(r, m, full, sec, l, l + suffix);
                }
                fclose(f);
            }
        }
        if (r.swaps.empty() && r.nativeSwaps.empty()) return;
        Log("[%s] [%s]: %zu clip swap(s) for %s%s, animfile %s", m.id.c_str(), sec.c_str(), r.swaps.size(), r.lhd ? "occupants of LHD vehicles" : r.lhdObject ? "LHD vehicles (object clips)" : ("item " + r.itemKey).c_str(), "", r.animfile.empty() ? "-" : r.animfile.c_str());
        for (auto& s : r.swaps) Log("    %s (%08X) -> %s (%08X)%s", s.fromName.c_str(), s.from, s.toName.c_str(), s.to, s.dropAfter >= 0 ? " [events filtered]" : "");
        gRules.push_back(r);
    }

    void InstallClipSwaps(const std::vector<Mod>& mods)
    {
        InitializeCriticalSection(&gLock);
        for (auto& m : mods) {
            char full[MAX_PATH];
            GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
            std::vector<char> secs(16384);
            GetPrivateProfileSectionNamesA(secs.data(), static_cast<DWORD>(secs.size()), full);
            for (const char* sp = secs.data(); *sp; sp += strlen(sp) + 1) {
                std::string sec = sp;
                if (sec != "clipswap" && sec.rfind("clipswap.", 0) != 0) continue;
                LoadRule(m, full, sec);
            }
        }
        if (gRules.empty()) return;
        for (auto& r : gRules)
            for (auto& sw : r.swaps) gByTo.emplace(sw.to, &sw);

        gTreeFind = reinterpret_cast<TreeFind_t>(Resolve(kTreeFind));
        gHandleInit = reinterpret_cast<HandleInit_t>(Resolve(kHandleInit));
        gWarehouse = reinterpret_cast<Warehouse_t>(Resolve(kWarehouse));
        gGetInventory = reinterpret_cast<GetInventory_t>(Resolve(kGetInventory));
        gGetCompA = reinterpret_cast<GetComp_t>(Resolve(kGetCompA));
        gGetCompB = reinterpret_cast<GetComp_t>(Resolve(kGetCompB));
        // InventoryIsItemEquipped::Check: original prologue, or already detoured by alias.cc (E9)
        {
            Func f = { "InventoryIsItemEquipped::Check", 0, kItemEquippedRva, kItemEquippedBytes };
            void* p = Resolve(f);
            uint8_t* raw = reinterpret_cast<uint8_t*>(Base() + kItemEquippedRva);
            if (!p && *raw == 0xE9) p = raw;
            gItemEquipped = reinterpret_cast<Check_t>(p);
        }
        if (!gTreeFind || !gHandleInit || !gItemEquipped || !gGetCompA || !gGetCompB) {
            Log("clipswap: helper functions unavailable for this build; clip swaps off");
            gRules.clear();
            return;
        }
        struct H { const Func* f; void* detour; void** orig; };
        H hs[] = {
            { &kSkelBind, reinterpret_cast<void*>(&HookBind), reinterpret_cast<void**>(&gBind) },
            { &kNodeCtor, reinterpret_cast<void*>(&HookCtor), reinterpret_cast<void**>(&gCtor) },
            { &kTaskBegin, reinterpret_cast<void*>(&HookBegin), reinterpret_cast<void**>(&gBegin) },
            { &kTaskRebuild, reinterpret_cast<void*>(&HookRebuild), reinterpret_cast<void**>(&gRebuild) },
        };
        constexpr int kN = 4;
        void* made[kN] = {};
        for (int i = 0; i < kN; ++i) {
            void* p = Resolve(*hs[i].f);
            if (!p || MH_CreateHook(p, hs[i].detour, hs[i].orig) != MH_OK) {
                Log("%s unavailable: clip swaps off", hs[i].f->name);
                for (int k = 0; k < i; ++k) MH_RemoveHook(made[k]);
                gRules.clear();
                return;
            }
            made[i] = p;
        }
        // enable bind before ctor before begin, so no swapped uid can reach an unhooked bind
        for (int i = 0; i < kN; ++i) {
            if (MH_EnableHook(made[i]) == MH_OK) Log("hooked %s", hs[i].f->name);
            else Log("enabling %s failed", hs[i].f->name);
        }
    }
}
