// Left-hand-drive (LHD) mod vehicles: play pre-mirrored character clips for the driver and the
// front passenger of an LHD car. NEW file, not wired yet (the loader owner adds the 4 hooks below).
//
// Why a loader part is needed [N data, spec: specs/VEHICLE.md 7.6]:
//  * Sleeping Dogs only has right-hand-drive cars. Vehicle.act picks the clips by ROLE, not by
//    side: Driver = Car_Drive_In / Idle / Out / ... at C_SeatSync01 / C_FeetSync01 and the door
//    track 3 (M_DoorR01) of Car_Drive_In_Object; Passenger = Car_Passenger_In ... at
//    C_SeatSync02 / C_FeetSync02 and track 1 (M_DoorL01). Nothing in the data mirrors a clip.
//  * sdpack vehicle-model --lhd builds the mirrored rig: driver anchors (C_SeatSync01,
//    C_FeetSync01 + facing of FeetSync02, C_HandSyncL/R reflected, pedals) on the LEFT, the
//    driver-door role bone M_DoorR01 on the left front door (the Traction Avant's front doors are
//    rear-hinged, so the right-door swing opens it outward), M_DoorL01 on the right front door,
//    steering wheel / M_Steer on the left. Object clips need no change.
//  * The character clips must then be mirrored across the sync bone's local XZ plane
//    (translation y -> -y, rotation (x,y,z,w) -> (-x,y,-z,w), Bip01 L* <-> R* tracks swapped):
//    written offline as <clip>_LHD AnimationResources (anim writer: `sdanim anim-mirror`, to be
//    added by the animation agent) into one file per mod, e.g. Data\Mods\Citroen\Citroen_LHD_Anims.bin.
//    Clip list: mods\citroen\lhd_clips.txt (155 Car_* clips of Vehicle.act).
//
// mod.ini:
//   [vehicle.citroen15]
//   propertyset=object-physical-vehicle-SDMOD_Citroen15
//   lhd=1
//   [clipswap.citroen_lhd]                       ; existing clipswap format + one key
//   when=lhd_vehicle                             ; NEW: rule applies to occupants of LHD vehicles
//   animfile=Data\Mods\Citroen\Citroen_LHD_Anims.bin
//   animfile_type=11
//   Car_Drive_In=Car_Drive_In_LHD                ; ... one line per clip of lhd_clips.txt
//
// Wiring for the loader owner (4 small changes, all in existing files):
//  1. mods.cc: parse `lhd=1` in [vehicle.*] (the F9 spawn section) into VehicleDef::lhd.
//  2. vehicle spawn (after SpawnObject returns the SimObject* `so` for a VehicleDef with lhd):
//        VehLhdRegister(so);        and on despawn/delete: VehLhdUnregister(so);
//  3. clipswap.cc RuleFor(ctx): for a rule with `when=lhd_vehicle` (instead of the item test):
//        if (VehLhdIsFrontOccupant(so)) return &r;
//     (so = *(ctx+0x10), the acting SimObject; the existing ctor/bind hooks then swap the names
//      and bind the mirrored resources exactly like weapon clip swaps). Rear passengers
//      (Passenger2/3, rear doors on their own sides) keep the stock clips.
//  4. hooks.cc: call VehLhdInit() once with the other Install* functions.
//
// Offsets used [I unless noted]:
//  * SimObject::GetComponentOfType GOG 0x190A60 (and the 0x52BE30 variant for objects with flag
//    bit 12 at +0x4C), as clipswap / tcguard already use [N].
//  * CharacterOccupantComponent type uid 0x96000001 (SDK sim/components/characteroccupantcomponent.hh),
//    layout from the SDK (SimComponent 0x40, qNode 0x10): mTargetType @+0x50 (eTargetTypeEnum:
//    4 = VEHICLE_DRIVER, 5 = VEHICLE_PASSENGER), mSeatIndex @+0x54, mCurrentVOC
//    (RebindingComponentHandle) @+0x58 -> m_pSimObject @+0x78 = the vehicle; sizeof 0x88 matches.
#include "engine.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <stdint.h>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

namespace sdmod
{
    using namespace eng;

    static constexpr Func kVlGetCompA = { "SimObject::GetComponentOfType (0x52BE30)", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45" };
    static constexpr Func kVlGetCompB = { "SimObject::GetComponentOfType (0x190A60)", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C" };
    static constexpr uint32_t kCharacterOccupantType = 0x96000001;
    static constexpr int kTargetDriver = 4, kTargetPassenger = 5;

    using VlGetComp_t = uint8_t*(__fastcall*)(uint8_t* simobject, uint32_t type);
    static VlGetComp_t gVlGetA, gVlGetB;
    struct LhdVehicle { uint32_t mod, propertySet; };
    static std::unordered_map<uint8_t*, LhdVehicle> gLhdVehicles;
    static SRWLOCK gLhdLock = SRWLOCK_INIT;

    void ClipSwapSetVehicleTest(bool (*)(uint8_t*, uint32_t, uint32_t)); // clipswap.cc (door object clips of LHD vehicles)
    static bool IsLhdVehicle(uint8_t* so, uint32_t mod = 0, uint32_t propertySet = 0)
    {
        AcquireSRWLockShared(&gLhdLock);
        auto vehicle = gLhdVehicles.find(so);
        bool h = vehicle != gLhdVehicles.end() && (!mod || vehicle->second.mod == mod)
            && (!propertySet || vehicle->second.propertySet == propertySet);
        ReleaseSRWLockShared(&gLhdLock);
        return h;
    }

    // ---- driver / passenger side of the on-foot interaction ---------------------------------------
    // [N GOG 0x3EB885..0x3EBDB4, the only writer of the per-player side flags read by
    // VehicleTargetedForInteractionOnFoot{Driver,Passenger}SideCondition (0x3E99E0 / 0x3E9A20:
    // table *0x23D8F40, +0x1BA driver side, +0x1BB passenger side)]: for the targeted vehicle it
    // computes d = dot(player.pos - vehicle.pos, vehicle row 1 (+Y = left)) at 0x3EBC58..0x3EBCB5
    // (rsi = player TransformNode, rdi = vehicle TransformNode, world matrix at +0x80) and sets the
    // PASSENGER-side flags when d > 0 (0x3EBCB9 comiss xmm2, xmm6; jbe -> driver side): RHD is
    // hard-coded. For a registered LHD vehicle the sign of d is flipped, so a player on the left
    // takes the normal driver route (Car_Drive_In) and on the right the via-passenger route.
    // Patch: 21 bytes at 0x3EBCA9 (mulss xmm0,[rdi+98h] / addss xmm2,xmm1 / addss xmm2,xmm0 /
    // comiss xmm2,xmm6 / jbe 3EBD10) -> absolute jump to a stub that does the same and XORs the sign
    // of xmm2 when rdi is the TransformNode of a registered LHD vehicle.
    static constexpr uint32_t kSidePatchRva = 0x3EBCA9;
    static const uint8_t kSideBytes[21] = { 0xF3, 0x0F, 0x59, 0x87, 0x98, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x58, 0xD1, 0xF3, 0x0F, 0x58, 0xD0, 0x0F, 0x2F, 0xD6, 0x76, 0x52 };
    static constexpr int kMaxLhdSlots = 64;
    static uint8_t* gSideBlock;       // [0x00] 16-B sign mask, [0x10] 64 node slots (0x200 B), [0x240] stub
    static volatile uint64_t* gNodeSlots;

    static void Emit64(uint8_t*& p, uint64_t v) { memcpy(p, &v, 8); p += 8; }

    static void InstallSidePatch()
    {
        uint8_t* site = reinterpret_cast<uint8_t*>(Base() + kSidePatchRva);
        if (memcmp(site, kSideBytes, sizeof(kSideBytes)) != 0) {
            Log("vehlhd: side decision at %p does not match (build?): LHD entry side NOT inverted", site);
            return;
        }
        gSideBlock = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!gSideBlock) { Log("vehlhd: VirtualAlloc failed: LHD entry side NOT inverted"); return; }
        memset(gSideBlock, 0, 0x1000);
        *reinterpret_cast<uint32_t*>(gSideBlock) = 0x80000000u; // sign of the scalar lane
        gNodeSlots = reinterpret_cast<volatile uint64_t*>(gSideBlock + 0x10);
        uint8_t* p = gSideBlock + 0x240;
        uint8_t* stub = p;
        const uint8_t head[] = { 0xF3, 0x0F, 0x59, 0x87, 0x98, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x58, 0xD1, 0xF3, 0x0F, 0x58, 0xD0, 0x50, 0x51, 0x48, 0xB8 };
        memcpy(p, head, sizeof(head)); p += sizeof(head);
        Emit64(p, reinterpret_cast<uint64_t>(gNodeSlots));                 // mov rax, slots
        const uint8_t loop[] = { 0xB9, 0x40, 0x00, 0x00, 0x00,              // mov ecx, 64
                                 0x48, 0x3B, 0x38,                          // next: cmp rdi, [rax]
                                 0x74, 0x0A,                                // je mirror
                                 0x48, 0x83, 0xC0, 0x08,                    // add rax, 8
                                 0xFF, 0xC9,                                // dec ecx
                                 0x75, 0xF3,                                // jnz next
                                 0xEB, 0x0D,                                // jmp done
                                 0x48, 0xB8 };                              // mirror: mov rax, mask
        memcpy(p, loop, sizeof(loop)); p += sizeof(loop);
        Emit64(p, reinterpret_cast<uint64_t>(gSideBlock));
        const uint8_t tail[] = { 0x0F, 0x57, 0x10,                          // xorps xmm2, [rax]
                                 0x59, 0x58,                                // done: pop rcx; pop rax
                                 0x0F, 0x2F, 0xD6,                          // comiss xmm2, xmm6
                                 0x77, 0x0E,                                // ja +14 (passenger side)
                                 0xFF, 0x25, 0, 0, 0, 0 };                  // jmp [rip] -> 0x3EBD10 (driver side)
        memcpy(p, tail, sizeof(tail)); p += sizeof(tail);
        Emit64(p, Base() + 0x3EBD10);
        const uint8_t j2[] = { 0xFF, 0x25, 0, 0, 0, 0 };                    // jmp [rip] -> 0x3EBCBE
        memcpy(p, j2, sizeof(j2)); p += sizeof(j2);
        Emit64(p, Base() + 0x3EBCBE);
        FlushInstructionCache(GetCurrentProcess(), gSideBlock, 0x1000);
        uint8_t patch[21];
        memset(patch, 0x90, sizeof(patch));
        patch[0] = 0xFF; patch[1] = 0x25; memset(patch + 2, 0, 4);
        uint64_t to = reinterpret_cast<uint64_t>(stub);
        memcpy(patch + 6, &to, 8);
        DWORD old;
        if (!VirtualProtect(site, sizeof(patch), PAGE_EXECUTE_READWRITE, &old)) { Log("vehlhd: VirtualProtect failed"); return; }
        memcpy(site, patch, sizeof(patch));
        VirtualProtect(site, sizeof(patch), old, &old);
        FlushInstructionCache(GetCurrentProcess(), site, sizeof(patch));
        Log("vehlhd: driver/passenger side decision at %p redirected (LHD vehicles flip the side, 64 slots)", site);
    }

    static void SetNodeSlot(uint8_t* vehicle, bool add)
    {
        if (!gNodeSlots || !vehicle) return;
        uint64_t node = reinterpret_cast<uint64_t>(*reinterpret_cast<uint8_t**>(vehicle + kSimObjectTransform));
        if (!node) return;
        int empty = -1;
        for (int i = 0; i < kMaxLhdSlots; ++i) {
            if ((gNodeSlots[i]) == node) {
                gNodeSlots[i] = add ? node : 0;
                return;
            }
            if (empty < 0 && !gNodeSlots[i]) empty = i;
        }
        if (add && empty >= 0) {
            gNodeSlots[empty] = node;
            return;
        }
        if (add) Log("vehlhd: more than %d LHD vehicles: %p keeps the RHD entry side", kMaxLhdSlots, vehicle);
    }

    void VehLhdReset()
    {
        AcquireSRWLockExclusive(&gLhdLock);
        gLhdVehicles.clear();
        ReleaseSRWLockExclusive(&gLhdLock);
        if (gNodeSlots) {
            for (int i = 0; i < kMaxLhdSlots; ++i) gNodeSlots[i] = 0;
        }
    }

    static void InstallEntrySideCheck();

    void VehLhdInit()
    {
        InstallSidePatch();
        InstallEntrySideCheck();
        ClipSwapSetVehicleTest(&IsLhdVehicle);
        gVlGetA = reinterpret_cast<VlGetComp_t>(Resolve(kVlGetCompA));
        gVlGetB = reinterpret_cast<VlGetComp_t>(Resolve(kVlGetCompB));
        Log("vehlhd: component lookup %s", gVlGetB ? "ok" : "UNAVAILABLE (LHD clip swaps disabled)");
    }

    void VehLhdRegister(uint8_t* vehicle, uint32_t mod, uint32_t propertySet)
    {
        if (!vehicle) return;
        AcquireSRWLockExclusive(&gLhdLock);
        gLhdVehicles[vehicle] = { mod, propertySet };
        ReleaseSRWLockExclusive(&gLhdLock);
        SetNodeSlot(vehicle, true);
        Log("vehlhd: vehicle %p registered as left-hand drive", vehicle);
    }

    void VehLhdUnregister(uint8_t* vehicle)
    {
        AcquireSRWLockExclusive(&gLhdLock);
        gLhdVehicles.erase(vehicle);
        ReleaseSRWLockExclusive(&gLhdLock);
        SetNodeSlot(vehicle, false);
    }

    static uint8_t* OccupantComponent(uint8_t* so)
    {
        if (!so || !gVlGetB) return nullptr;
        uint16_t f = *reinterpret_cast<uint16_t*>(so + 0x4C);
        if (f & 0x4000) {
            auto* table = *reinterpret_cast<uint8_t**>(so + 0x68);
            return table ? *reinterpret_cast<uint8_t**>(table + 0x2C0) : nullptr;
        }
        // bits 14/15 (0xC000) mark characters / vehicles (vehweapon.cc), NOT dying objects: the
        // first build rejected them here, so the test never saw a character (round-2 log: no swap)
        VlGetComp_t get = (f & 0xF000) && gVlGetA ? gVlGetA : gVlGetB;
        return get(so, kCharacterOccupantType);
    }

    // ---- the actor's current vehicle ----------------------------------------------------------
    // Route A [N, vehweapon.cc TargetOf]: the actor's targeting system, slot eTARGET_TYPE_VEHICLE
    // (28), the slot Vehicle.act's TargetIsPlaying conditions use; it is set when the enter
    // interaction starts. Targeting component: characters / vehicles (flags 0xC000 at +0x4C)
    // [[so+0x68]+0x140], else GetComponentOfType(so, *0x2087160); vfunc +0x78 -> TargetingSystem;
    // index map ts+0x60 (+8+type), entries ts+0x58 stride 0x38, target SimObject* at +0x28.
    static constexpr uint32_t kTargetingCompUid = 0x2087160;
    static constexpr uint32_t kTargetVehicle = 28;

    static uint8_t* VehicleTargetOf(uint8_t* so)
    {
        uint16_t flags = *reinterpret_cast<uint16_t*>(so + 0x4C);
        uint8_t* comp = nullptr;
        if (flags & 0xC000) {
            uint8_t* arr = *reinterpret_cast<uint8_t**>(so + 0x68);
            if (arr) comp = *reinterpret_cast<uint8_t**>(arr + 0x140);
        } else if (gVlGetB) {
            uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kTargetingCompUid);
            if (uid != 0xFFFFFFFF) comp = gVlGetB(so, uid);
        }
        if (!comp) return nullptr;
        using V_t = uint8_t*(__fastcall*)(uint8_t*);
        uint8_t* ts = (*reinterpret_cast<V_t**>(comp))[0x78 / 8](comp);
        if (!ts) return nullptr;
        uint8_t* map = *reinterpret_cast<uint8_t**>(ts + 0x60);
        uint8_t* ents = *reinterpret_cast<uint8_t**>(ts + 0x58);
        if (!map || !ents) return nullptr;
        uint8_t i = map[8 + kTargetVehicle];
        return i ? *reinterpret_cast<uint8_t**>(ents + i * 0x38 + 0x28) : nullptr;
    }

    // Vehicle.act's driver entry, locked break-in and hijack use TargetRelativePosition
    // for the left and right approach sectors. The predictive stream flags are separate.
    static constexpr Func kEntrySide = { "TargetRelativePosition::Match", 0, 0x28E8C0,
        "40 55 56 41 56 48 8D 6C 24 D0 48 81 EC 30 01 00 00" };
    using EntrySide_t = bool(__fastcall*)(const uint8_t* cond, uint8_t* ctx);
    static EntrySide_t gEntrySide;

    static bool __fastcall MatchEntrySide(const uint8_t* cond, uint8_t* ctx)
    {
        constexpr uint32_t left = 0x4096AAAA, right = 0x3FC8888C;
        // These flags and angular widths match the opposed side sectors in Vehicle.act.
        uint32_t center = *reinterpret_cast<const uint32_t*>(cond + 0x1C);
        if ((center == left || center == right) &&
            *reinterpret_cast<const uint32_t*>(cond + 0x18) == 0x0302011C &&
            *reinterpret_cast<const uint32_t*>(cond + 0x20) == right &&
            cond[0x24] == 1 && !cond[0x25] && !cond[0x26] && !cond[0x27] && ctx) {
            auto* actor = *reinterpret_cast<uint8_t**>(ctx + 0x10);
            if (actor && IsLhdVehicle(VehicleTargetOf(actor))) {
                alignas(16) uint8_t mirrored[0x28];
                memcpy(mirrored, cond, sizeof(mirrored));
                *reinterpret_cast<uint32_t*>(mirrored + 0x1C) = center == left ? right : left;
                bool matches = gEntrySide(mirrored, ctx);
                static volatile LONG reported;
                if (matches && InterlockedIncrement(&reported) <= 12)
                    Log("vehlhd: matched mirrored %s approach sector", center == left ? "passenger" : "driver");
                return matches;
            }
        }
        return gEntrySide(cond, ctx);
    }

    static void InstallEntrySideCheck()
    {
        void* fn = Resolve(kEntrySide);
        if (fn && MH_CreateHook(fn, reinterpret_cast<void*>(&MatchEntrySide),
                               reinterpret_cast<void**>(&gEntrySide)) == MH_OK && MH_EnableHook(fn) == MH_OK)
            Log("vehlhd: Vehicle.act entry side check installed");
    }

    // diagnostics: one line per (actor, outcome) change
    struct Diag { uint8_t* so; int outcome; };
    static std::vector<Diag> gDiag;
    static SRWLOCK gDiagLock = SRWLOCK_INIT;
    static void Report(uint8_t* so, int outcome, const char* fmt, ...)
    {
        AcquireSRWLockExclusive(&gDiagLock);
        bool fresh = true, known = false;
        for (auto& d : gDiag)
            if (d.so == so) { known = true; fresh = d.outcome != outcome; d.outcome = outcome; break; }
        if (!known && gDiag.size() < 256) gDiag.push_back({ so, outcome });
        ReleaseSRWLockExclusive(&gDiagLock);
        if (!fresh) return;
        char line[512];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(line, sizeof(line), fmt, ap);
        va_end(ap);
        Log("vehlhd: actor %p: %s", so, line);
    }

    // true when `so` (a character) is in / entering / exiting a registered LHD vehicle as driver or
    // front passenger. The clip list contains only driver and front-passenger clips (rear seats
    // keep the stock clips), so the role only matters to keep rear passengers out:
    //  A. targeting slot eTARGET_TYPE_VEHICLE = a registered LHD vehicle (covers the whole
    //     enter -> drive -> exit cycle [I: set from the start of the interaction]);
    //  B. CharacterOccupantComponent (0x96000001): vehicle @+0x78 registered; its target type
    //     @+0x50 (4 driver, 5 passenger, 6/7 rear) excludes rear passengers when present [I layout].
    // ---- stickiness for the exit -----------------------------------------------------------------
    // The exit branches release the vehicle target / occupant at their start (TargetReleaseTrack,
    // VehicleInteractTrack in Vehicle.act), so the test above can fail exactly while Car_Drive_Out
    // / Car_Drive_Quike_Out are built (round-3 report: exit on the wrong side). An actor confirmed
    // as an LHD occupant stays one while it is within kStickyRadius of that vehicle and no other
    // vehicle is its target, or for kStickyMs after the last confirmation. Only Car_* clips are in
    // the swap list, so this cannot touch on-foot animation.
    static constexpr float kStickyRadius = 4.0f;
    static constexpr ULONGLONG kStickyMs = 6000;
    struct Sticky { uint8_t* actor; uint8_t* vehicle; ULONGLONG last; };
    static std::vector<Sticky> gSticky;
    static SRWLOCK gStickyLock = SRWLOCK_INIT;

    static bool WorldPos(uint8_t* so, float* p)
    {
        uint8_t* tn = so ? *reinterpret_cast<uint8_t**>(so + kSimObjectTransform) : nullptr;
        if (!tn) return false;
        const float* m = reinterpret_cast<const float*>(tn + kTransformWorld);
        p[0] = m[12]; p[1] = m[13]; p[2] = m[14];
        return true;
    }

    static void Confirm(uint8_t* actor, uint8_t* vehicle)
    {
        AcquireSRWLockExclusive(&gStickyLock);
        ULONGLONG now = GetTickCount64();
        for (auto& st : gSticky)
            if (st.actor == actor) { st.vehicle = vehicle; st.last = now; ReleaseSRWLockExclusive(&gStickyLock); return; }
        if (gSticky.size() < 64) gSticky.push_back({ actor, vehicle, now });
        ReleaseSRWLockExclusive(&gStickyLock);
    }

    static uint8_t* StickyVehicle(uint8_t* actor, ULONGLONG* age)
    {
        AcquireSRWLockShared(&gStickyLock);
        uint8_t* v = nullptr;
        for (auto& st : gSticky)
            if (st.actor == actor) { v = st.vehicle; *age = GetTickCount64() - st.last; break; }
        ReleaseSRWLockShared(&gStickyLock);
        return v;
    }

    bool VehLhdIsFrontOccupant(uint8_t* so)
    {
        if (!so) return false;
        uint8_t* occ = OccupantComponent(so);
        int target = occ ? *reinterpret_cast<int*>(occ + 0x50) : -1;
        uint8_t* occVeh = occ ? *reinterpret_cast<uint8_t**>(occ + 0x78) : nullptr;
        uint8_t* tgtVeh = VehicleTargetOf(so);
        bool viaOcc = occVeh && IsLhdVehicle(occVeh);
        bool viaTgt = tgtVeh && IsLhdVehicle(tgtVeh);
        if (viaOcc && (target == 6 || target == 7 || target == 8)) {
            Report(so, 1, "rear passenger (occupant target %d) of LHD vehicle %p: stock clips", target, occVeh);
            return false;
        }
        if (viaOcc || viaTgt) {
            Confirm(so, viaTgt ? tgtVeh : occVeh);
            Report(so, 2, "LHD occupant (vehicle target %p, occupant comp %p target %d vehicle %p): mirrored clips", tgtVeh, occ, target, occVeh);
            return true;
        }
        ULONGLONG age = 0;
        uint8_t* sv = StickyVehicle(so, &age);
        bool otherVehicle = (tgtVeh && tgtVeh != sv) || (occVeh && occVeh != sv);
        if (sv && !otherVehicle && IsLhdVehicle(sv)) {
            float a[3], b[3];
            float d = (WorldPos(so, a) && WorldPos(sv, b)) ? sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])) : 1e9f;
            if (d < kStickyRadius || age < kStickyMs) {
                Report(so, 4, "sticky LHD occupant of %p (target / occupant released; %.2f m away, %llu ms since confirmed): mirrored clips", sv, d, age);
                return true;
            }
        }
        if (tgtVeh || occVeh)
            Report(so, 3, "not an LHD occupant: vehicle target %p, occupant comp %p target %d vehicle %p", tgtVeh, occ, target, occVeh);
        return false;
    }
}
