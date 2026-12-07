// Item aliases for ActionTree conditions (spec: specs/ANIMATION.md).
//
// Character/weapon behaviour branches (reload, magazine spawn, bolt clip) are gated on specific
// inventory items, e.g. Chan.act Reload/Anims/DEFAULT/SMG fires only for items 55/57/58/59. A mod
// weapon on its own DLC item slot matches none of them. With `[actiontree] alias.<item key>=
// <stock item enum name>` in mod.ini, when one of these checks fails and the condition asks for the
// stock item, the check is re-run on a stack copy of the condition with the mod item instead.
// The shared tree data is never written; stock weapons are unaffected.
//
//  InventoryIsItemEquipped::Check   GOG 0x283440, item at condition+0x18
//  TargetInventoryItemCondition     GOG 0x28C200, item at condition+0x1C
#include "engine.hh"
#include "log.hh"
#include "mods.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <map>
#include <string.h>

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s); // content.cc

    static constexpr Func kItemEquipped = { "InventoryIsItemEquipped::Check", 0, 0x283440, "40 53 48 83 EC 20 48 8B D9 48 8B 4A 10 48" };
    static constexpr Func kTargetItem = { "TargetInventoryItemCondition::Check", 0, 0x28C200, "40 53 48 83 EC 20 48 8B C2 8B 51 18 48 8B" };

    using Check_t = bool(__fastcall*)(uint8_t*, void*);
    static Check_t gItemEquipped, gTargetItem;
    static std::multimap<int, int> gAliases; // stock item -> mod item(s)

    static bool Retry(Check_t orig, uint8_t* cond, void* ctx, uint32_t field)
    {
        int asked = *reinterpret_cast<int*>(cond + field);
        auto range = gAliases.equal_range(asked);
        for (auto it = range.first; it != range.second; ++it) {
            alignas(16) uint8_t copy[0x80];
            memcpy(copy, cond, sizeof(copy));
            *reinterpret_cast<int*>(copy + field) = it->second;
            if (orig(copy, ctx)) return true;
        }
        return false;
    }

    static bool __fastcall HookItemEquipped(uint8_t* cond, void* ctx)
    {
        return gItemEquipped(cond, ctx) || (!gAliases.empty() && Retry(gItemEquipped, cond, ctx, 0x18));
    }
    static bool __fastcall HookTargetItem(uint8_t* cond, void* ctx)
    {
        return gTargetItem(cond, ctx) || (!gAliases.empty() && Retry(gTargetItem, cond, ctx, 0x1C));
    }

    static int ItemIndex(const std::string& name)
    {
        uint32_t h = Hash32(name.c_str());
        auto syms = reinterpret_cast<const uint32_t*>(Base() + kInventoryItemSymbols);
        for (int i = 0; i < 209; ++i) if (syms[i] == h) return i;
        return -1;
    }

    bool IsRifleAnimationItem(int item)
    {
        static const int rifleItems[] = {
            ItemIndex("eINVENTORY_ITEM_RIFLE_ASSAULT"),
            ItemIndex("eINVENTORY_ITEM_RIFLE_ASSAUL_TAC"),
            ItemIndex("eINVENTORY_ITEM_RIFLE_ASSAULT_DLC"),
            ItemIndex("eINVENTORY_ITEM_RIFLE_DEUS_EX"),
            ItemIndex("eINVENTORY_ITEM_RIFLE_GRENADE"),
            ItemIndex("eINVENTORY_ITEM_RIFLE_TEAR_GAS"),
        };
        if (item <= 0) return false;
        for (const int rifle : rifleItems) {
            if (rifle == item) return true;
            const auto range = gAliases.equal_range(rifle);
            for (auto it = range.first; it != range.second; ++it) {
                if (it->second == item) return true;
            }
        }
        return false;
    }

    void InstallItemAliases(const std::vector<Mod>& mods)
    {
        for (auto& m : mods) {
            char full[MAX_PATH];
            GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
            for (auto& it : m.items) {
                if (!it.index) continue;
                char base[96];
                GetPrivateProfileStringA("actiontree", ("alias." + it.key).c_str(), "", base, sizeof(base), full);
                if (!base[0]) continue;
                int bi = ItemIndex(base);
                if (bi <= 0) { Log("[%s] alias.%s: unknown item %s", m.id.c_str(), it.key.c_str(), base); continue; }
                gAliases.emplace(bi, it.index);
                Log("[%s] actiontree alias: %s (%d) also satisfies checks for %s (%d)", m.id.c_str(), it.slot.c_str(), it.index, base, bi);
            }
        }
        if (gAliases.empty()) return;
        for (auto* f : { &kItemEquipped, &kTargetItem }) {
            void* p = Resolve(*f);
            void* detour = (f == &kItemEquipped) ? reinterpret_cast<void*>(&HookItemEquipped) : reinterpret_cast<void*>(&HookTargetItem);
            void** orig = (f == &kItemEquipped) ? reinterpret_cast<void**>(&gItemEquipped) : reinterpret_cast<void**>(&gTargetItem);
            if (p && MH_CreateHook(p, detour, orig) == MH_OK && MH_EnableHook(p) == MH_OK) Log("hooked %s", f->name);
            else Log("%s unavailable: item aliases inactive for it", f->name);
        }
    }
}
