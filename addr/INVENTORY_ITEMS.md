# Inventory items in the GOG `sdhdship.exe`: enum flow, gates, HUD, localization, saves

All RVAs are for the GOG build. They were verified by content (disassembly, strings, xrefs, struct offsets) using `scripts/gogx.py`, `dis.py` and `xmlstrings.py`, plus throwaway scratch scripts that hash names and decode the switch table.
Constants are in `loader/src/addr_items.hh`.
A claim not marked **UNVERIFIED** was read directly from the code.

## 0. Corrections to what was assumed

1. **DLC_03 is not the Silver Baller.** `propprofiles-manifest` does contain an entry `eINVENTORY_ITEM_DLC_03 → propprofiles-eINVENTORY_ITEM_DLC_03` ("Silver Baller", cost 10), but no object uses that symbol. The real Silver Baller is `object-physical-weapon-firearm-pistol-HandGun_Hitman001`:
   - `simObjectInventoryItem` symUID 0x8726AFD6, which is `qStringHash32("eINVENTORY_ITEM_PISTOL_HITMAN")`, enum **39**.
   - `AmmoInventoryItem = eINVENTORY_ITEM_PISTOL_45CAL_AMMO`.
   - Icon `Icons_Weapon_SILVERBALLER_PISTOL`, which the icon switch maps to item 39.

   So DLC_01..25 are wired into **no** stock gameplay at all. DLC_03 is only reserved, because it has a manifest entry. The only stock "DLC" weapon item is `eINVENTORY_ITEM_RIFLE_ASSAULT_DLC` (43).
2. **The ItemProfile layout** (stride 0x38) is:
   - +0x00 flag bits
   - +0x04 ItemCost
   - +0x08 ItemDescriptionBuff (an ePLAYER_BUFF value)
   - +0x10 ItemCaptioning
   - **+0x18 ItemName**
   - **+0x20/+0x28/+0x30 ItemDescription**: either the `ItemDescriptionList` [3], or the `ItemDescription` string copied into all three slots.

   See §1.3.
3. **The enum has two different symbol→index paths** (§1.2). Only one of them knows the DLC slots. Without a fallback hook, a weapon whose `simObjectInventoryItem` is `eINVENTORY_ITEM_DLC_01` becomes item 0 (INVALID) and is **refused** by the inventory.

## 1. Symbol ↔ enum mapping

### 1.1 The static array `0x23B8540` (`qSymbol[209]`, index = enum value)
- Each enum name is a global `qSymbol`. A static initializer, one per name, runs `qStringHash32(name)` (0x18B730, case-sensitive CRC32, seed ~0) and then calls `qSymbol(uid, debugName)` (0x1621A0). For example, 0x14A6890 does this for `eINVENTORY_ITEM_DLC_01`, storing into global 0x23B7C64.
- The dynamic initializer **0x149FEE0** then copies those 209 globals, in order, into `0x23B8540[0..208]`. A second static routine at 0x15FA2A0 passes the array (elem 4, count 0xD1) to 0x12AD6A8. **UNVERIFIED:** this looks like an array destructor/atexit registration.
- The array order matches the SDK `eInventoryItemEnum` exactly. All 209 entries were diffed: **DLC_01 = 184 … DLC_25 = 208** and `NUM_INVENTORY_ITEMS` = 209.
- Users index it **enum→symbol**, or scan it linearly **symbol→enum**:

| RVA | Function | Use |
|---|---|---|
| 0x5390E0 | ItemProfiles init | `Get<qSymbol>(manifest, arr[i])` for i < 209 |
| 0x520D10 | InventoryComponent::AddInventoryList | linear scan `propset->mName(+0x40) == arr[i]`, then `m_InventoryItems[i]` (+0x5C) |
| 0x4B7AE0 | restore inventory from the save stats | for i < 209: `MapInt[arr[i]]` → `inv+0x5C+i*4` |
| 0x4C7960 | GameStatTracker: write InventoryItems stat | `MapInt_Set(&arr[item], qty)` |
| 0x4C3580 / 0x4C37C0 / 0x2EF8AA | weapon-ID stat bookkeeping | `&arr[enum]` |

These paths handle DLC slots like any other index.

### 1.2 `TracksEnum<eInventoryItemEnum>` at `0x23B79B0`: the gameplay path
- It is constructed by 0x14A1300 → **0x267EC0** `TracksEnum(this, "Global/Act/InventoryItems.xml")`. That constructor only stores the file name (+0x28) and links the object into the TracksEnum registry (list head 0x23AFFE8).
- `InitGameSystems` at **0x421BF0** calls **0x4230C0** with `"Data\\"`. That walks the registry and calls **0x4233C0** per enum. 0x4233C0 parses the XML and builds a table of 0x48 bytes (tag `TRACKSENUMXML`) with these fields:

  | Offset | Field |
  |---|---|
  | +0x00 | enum uid |
  | +0x08 | qArray names |
  | +0x18 | qArray `qStringHash32(name)` |
  | +0x28 | qArray aux (0) |
  | +0x38 | qArray values: `id` attribute, default = running index |

  The table is appended to `this+0x18` (count) / `this+0x20` (table*[]). After that, pending bindings (`this+0x30`) are resolved (0x423DFF → 0x2710B0).
- **The shipped `data\global\act\inventoryitems.xml` has only 184 entries** (INVALID..PACKAGE_PAPER). It has no DLC_01..25. There is exactly one copy, in the Global archive at entry 0x2B109C94, and the extracted copy is in `ports/sleepingdogs/cache/xml/`. The upstream `Files/Global/Act/InventoryItems.xml` is identical.
- **0x2710B0 `bool TracksEnum::ResolveBinding(TracksEnum* this, Binding* b)`**: scans every table for `b->uid` (+0x10). On a hit it writes `b->value` (+0x14) = values[i], `b->index` (+0x18) = i, and `b->aux` (+0x1C) = aux[i], then returns true. On a miss it prints `"WARNING: TracksEnum<T>::ResolveBinding: Could Not Resolve Binding…"` (0x2110 is a no-op printf) and returns false. Callers zero-initialise +0x14, so **a miss gives enum 0**. If no table is loaded yet, callers link the binding into the pending list (+0x30) instead.
  - The binding layout is {qNode prev,next; u32 uid; s32 value; s32 index; s32 aux}. It is built on the caller's stack.
- **0x26E490 `int TracksEnum::GetEnum(TracksEnum*, const qSymbol*)`** is a wrapper (binding + ResolveBinding, returns +0x14). Many callers **inline** the same sequence and call 0x2710B0 directly. Those are 0x544430, 0x512660, 0x283E38, 0x4EE065, 0x4F454F, 0x54A19D, 0x56A727 and 0x5837CA.
- Users of the TracksEnum path (symbol → enum), which is where gameplay gets item enums:
  - **InventoryItemComponent**:
    - 0x546B50 creates the component when the set has `component_InventoryItem`.
    - The constructor 0x5182E0 calls **0x544430 `InitFromSchema(this, props, schema*)`**. That sets `m_eInventoryItem`(+0x68) = TracksEnum(schema->simObjectInventoryItem at +8), `m_symInventoryItem`(+0x6C) = the symbol, and `m_iQuantity`(+0x70) = rand(min +0, max +4).
  - **FireModeInfo::InitFromPropertySet** (0x536D80) at 0x537A17..0x537A4C: `String AmmoInventoryItem` → qSymbol (0x180910) → 0x26E490 → `FireModeInfo+4` (the ammo item enum).
  - 0x4C3580 / 0x4C37C0 (save-stat weapon bookkeeping, below), the UI help prompt 0x5125D0, and the script/UI users listed above.
- **Consequence:** a mod weapon with `simObjectInventoryItem = eINVENTORY_ITEM_DLC_01` gets `m_eInventoryItem = 0`. Then **AddObjectToInventory (0x520ED0) rejects it**: at 0x520FC1, `item->+0x68 == 0` jumps to the exit. The same happens for an `AmmoInventoryItem` that names a DLC slot: the ammo item becomes 0. **DLC slots do not resolve like the others unless the hook in §6a is installed.**

### 1.3 ItemProfiles (0x5390E0, global `0x240DD60`, 209 × 0x38, tag `ItemProfiles`)
- The loop runs for i < 209. It calls `Get<qSymbol>(manifest, arr[i], 1)` (0x1EA060). If that returns null, the index is skipped.
- Otherwise it calls 0x1F7BF0 (symbol → set). **If that set is missing, the whole loop aborts** (0x5392FD prints "Searching for property set…" and returns false), so every later index gets no profile.
- Fields filled:
  - flags: bit k = Bool(`0x23B7D88[k]`), for k = DEFAULT_CARRY, DEFAULT_DROP, AUTO_PICKUP, DROP_ON_GRAPPLE, IGNORE_DAMAGE, LEFT_HAND_ONLY (`eITEM_PROPERTIES_*`)
  - +4 `ItemCost` (Int32)
  - +8 `ItemDescriptionBuff`, a Symbol resolved through TracksEnum 0x23B8240 (12-entry ePLAYER_BUFF_*, a static table built from 0x2066700)
  - +0x10 `ItemCaptioning`
  - +0x18 `ItemName`
  - +0x20..0x30 `ItemDescriptionList`[3], or `ItemDescription` ×3
- Accessors:

  | RVA | Accessor | Returns |
  |---|---|---|
  | 0x52B140 | Caption(item) | +0x10 |
  | 0x52ED70 | Name(item) | +0x18 |
  | 0x52CE70 | Description(item, i) | +0x20+8i |
  | 0x52C8A0 | Cost(item) | +4 |
  | 0x535C60 | HasProperty(item, bit) | flag bit |
  | 0x54C8E0 | cost override, item 104 only | — |

  Item 0 returns an empty string or 0.
- The only consumer of Name/Caption/Description is **0x543100**, the vendor/"social purchase" prompt for `InventoryComponent::m_SellableItem` (+0x3A0). It copies the raw strings into the prompt with 0x18B220. Cost is also read by 0x28E740 and 0x2F83E0. **The weapon HUD does not use ItemProfiles.**

## 2. DLC gating
- None of these paths reference any DLC, entitlement or ownership logic: inventory, ItemProfiles, the icon switch, HUD ammo, or the save stats. That covers 0x520ED0, 0x5214F0, 0x544430, 0x546B50 and 0x5390E0, checked with `xmlstrings` to depth 3 plus a review of their callees.
- `UNLOCK_ALL_DLC` exists only as static `qSymbolUC` globals (0x217444C, 0x23BB690, 0x2431F94). Nothing in code reads them; the `refs` hits were adjacent-global false positives.
- DLC gating exists elsewhere and is unrelated to items:
  - `InstalledDLCBitField`
  - `dlcproductid` / `dlcdisabled` (stat and GameSlice definitions, around 0x48E100 and 0x4AF2D0)
  - `IsDLCMoveUnlockedCondition` (moves)
  - `Collectible_DLC_*` / `EnableDLCxxCollectibleIndicators` (collectibles)
  - `SteamImplementation::OnDLCInstalled`
- **Capacity gate (not DLC-related):** `AddQuantity` 0x5214F0 clamps to `gInventoryItemCapacity[item]` (`0x240DF60`, int[209]).
  - Static init 0x536420 sets every entry to 1, then items 18 and 19 to 1000.
  - **0x5395A0** (weapon-props reload/ammo transfer) writes `cap[FireModeInfo.ammoItem] = FireModeInfo.AmmoTotalCapacity(+0xC)`.
  - So a DLC weapon item (quantity 1) works as is. A mod-owned ammo slot gets its capacity from the weapon's `AmmoTotalCapacity` once that weapon's props are processed.
- **Verdict:** with the §6a TracksEnum fallback installed, a DLC_01 weapon picked up in the world gets `m_eInventoryItem = 184`. `AddQuantity` accepts 1 ≤ 1, it is equipped, and it fires using whatever ammo item its `AmmoInventoryItem` resolves to. Without the fallback it is refused (enum 0).
  - **UNVERIFIED:** weapon-wheel and shop screens were not traced. Equip (Steam 0x526F80) was not re-checked.
- Side effect: when `AddQuantity` overflows or underflows, the warning reads the name table `tables[0]->names[item]`, which is out of bounds for item ≥ 184 (a heap read). The value is only passed to the no-op printf 0x2110, so it is harmless.

## 3. Weapon HUD

### Icon
- **0x5EA0F0 `bool GetInventoryItemIcon(int item, const char** outTexturePack, const char** outIconName)`** is a leaf function with no `.pdata`.
- It is a `switch(item-1)` over 0..0x9F, i.e. items 1..160, using byte table 0x5EA720 and dword table 0x5EA63C.
- Each case writes `*r8 = "Icons_Weapon_X"` and `*rdx = "Data\\UI\\Icons_Weapon_X_TP.perm.bin"`. A few use the `…_X.perm.bin` form, e.g. DUFFLEBAG and GROCERYBAG.
- **Default** (item 0, or item > 160, which includes all DLC 184..208): `*r8 = "Invalid"`, `*rdx = NULL`, return true. **DLC_01..25 have no icon entry.**
- Examples: 39 PISTOL_HITMAN → `Icons_Weapon_SILVERBALLER_PISTOL`; 43 RIFLE_ASSAULT_DLC → `Icons_Weapon_ACT02`; 155/156 PISTOL_50CAL_GOL/SIL → `Icons_Weapon_GOLD50`.
- Callers:
  - HUD weapon slot update (chunk 0x619D5A, call 0x619F8C). It takes `equipped InventoryItemComponent->m_eInventoryItem (+0x68)` and stores the icon name at `slot+0x20` and the path at `slot+0x28`. The camera gets a special `Icon_camera`.
  - Help-prompt builder 0x5125D0, which resolves the symbol through TracksEnum first.
- Texture packs are loaded by **0x5C1D20 `UITextureManager::LoadTexturePack(mgr, const char* path, prio, cb, param)`** (tag `TexturePackReference`). It hashes the path with `qStringHashUpper32` to dedupe, then calls `DataStreamer::QueueStream(path)` (0x22C6D0), which goes through BigFile lookup.
  - **UNVERIFIED:** the exact HUD call site that passes `slot+0x28` to it. Help-prompt packs go 0x60D370 → 0x5C1D20.
- Naming rules, verified on stock data in `cache/names.tsv` and `texindex.tsv`:
  - The texture resource uid = `qStringHash32(UPPER(iconName))`, e.g. 0x2A720F76 = `ICONS_WEAPON_GOLD50`, type CDBFA090 (texture), 64×64. SILVERBALLER is 128×64.
  - The archive entry hash = `qStringHashUpper32(path)`, e.g. `DATA\UI\ICONS_WEAPON_GOLD50_TP.PERM.BIN` = 0xFAD522F7.
- **A DLC_01 icon can be added additively.**
  1. Ship a new pack `Data\UI\Icons_Weapon_<MODKEY>_TP.perm.bin`. It is a new file with a new archive hash, mounted through the loader's own .bix/.big or a loose-file mechanism.
  2. It must contain one texture named `ICONS_WEAPON_<MODKEY>` (new uid).
  3. Hook 0x5EA0F0 so it returns `"Icons_Weapon_<MODKEY>"` plus that path, only when the stock result is the default (`*outTexturePack == NULL`) and the item is a claimed slot.
  - **UNVERIFIED:** how Flash binds the name to the texture (assumed to work like the stock icons, by name hash).

### Ammo counter
The HUD reads it through the weapon:
- 0x52B450: clip = `weapon->+0xD4[mode]`.
- 0x52B470: clip capacity = `FireModeInfo+8`.
- 0x52B490: reserve. It reads `inv = weapon->+0xB8->+0x60` (InventoryComponent) and `ammo = FireModeInfo(+0xB0[+0xAC])->+4` (the AmmoInventoryItem enum). It returns `inv->m_InventoryItems[ammo]` (+0x5C+4·ammo) / clip, or 1 if `m_InfiniteSellableItem`(+0x3A8) is set and `ammo == m_SellableItem`(+0x3A0).
- `m_bCheatUnlimitedAmmo` is at +0x3A9.

So ammo works for any item index that `AmmoInventoryItem` resolves to. That means stock ammo items always work, and a mod ammo slot works only with the §6a fallback.

## 4. Localization
- Dictionaries are loaded by **0xA304B0 `UIGfxTranslator::loadDictionary(translator, const char* name)`**. It allocates 0x348 bytes (0x5C3D20), loads `Data\UI\Localization\<LANG>_<name>.bin` via 0xA275E0, and links the dictionary into the list at `translator+0x80`.
  - The translator is `(*(void**)0x249C1C0)->+0x180`.
  - Names loaded: `Global` and `Front-End` (InitGameSystems 0x4228CA / 0x4228E4); `Gameplay`, `GameplayAct1..3`, `GameplayDLCCommon`, `GameplayDLCNinNP` and `GameplayDLCCNY` (0x412C3D..); plus others.
- **0xA28280 `const char* UIGfxTranslator::GetString(UIGfxTranslator* this, uint32_t keyUid)`** is the lookup.
  - Convention: MS x64 `__fastcall`; `this` in rcx, uid in edx, result in rax.
  - It walks every dictionary node (+0x338 → resource; +0x60 offset to the uid array, +0x68 to the strings, which are packed and walked with strlen) and returns the string, or **NULL when the key is missing**.
  - `keyUid` = **`qStringHashUpper32(key without '$')`** (0x18BB00).
  - Callers:
    - **0x612F80 `UIHKGFxTranslator::Translate`** (vtable 0x17DFA50 slot 2; the Scaleform `Translator::Translate` override). For text starting with `$`, it skips the `$`, narrows, strips `\r`, hashes, calls 0xA28280, then converts the result as UTF-8 (0x96CC30) into the text field.
    - **0x612ED0** (UIHKGFxTranslator vtable slot 5, used by C++ code). It calls 0xA28280 and copies the hit into a 512-entry qString ring at `this+0x90`.
    - **0xA28390** (`UIGfxTranslator::Translate`, base vtable 0x17DDEC0), via 0xA28434.
  - Because every path, Flash `$KEY` or C++, goes through 0xA28280, that is the single hook point.
- Weapon `Description` (`$HUD_WEAPON_…`) and the other `$HUD_…` keys resolve this way. **UNVERIFIED:** the exact C++ reader of the weapon `Description` property was not found (several `Description` symbol globals exist).
- ItemName and ItemDescription are plain strings copied raw (§1.3). A mod can give them plain text, or a `$KEY`. **UNVERIFIED:** whether the purchase prompt's text field translates `$`.
- Note: a NULL result also happens for stock keys whose dictionary is not loaded at the moment (e.g. Act-2 keys during Act 1). The fallback table should therefore only answer keys the mod owns. Stock keys would never match it anyway.

## 5. Saves
- Inventory quantities are saved **by item symbol, not by index**. The snapshot is GameStatTracker (0x24084D0); `+0x1810` = `mpSnapshots[0]`.
  - `GameSnapshot+0xF48` = `mpMapInts[15]` = `MapInt32Stat::InventoryItems`. The SDK layout gives `mpMapInts` at 0xED0, and 0xED0 + 15·8 = 0xF48.
  - Each entry is a {qSymbol uid, int} pair.
  - Write: 0x4C7960 (called by AddQuantity for the local player) → `MapInt_SetValue` 0x4BDC00(map, &arr[item], qty).
  - Read: 0x4B7AE0 (from 0x494F90) loops i < 209 and does `inv->m_InventoryItems[i] = map[arr[i]]`, defaulting to 0.
- The saved weapons are PropertySet **names** in the snapshot IDs (`mIDs` at +0x1E0, 4 bytes each):
  - +0x238 = ID[22] Equipped
  - +0x23C = ID[23] WeaponEquipped
  - +0x240 = ID[24] WeaponStowed

  0x4C3580 and 0x4C37C0 look those sets up with FindPropertySet and skip any that are missing. They read `AmmoInventoryItem` and `component_InventoryItem.simObjectInventoryItem` through TracksEnum and zero those quantities. **UNVERIFIED:** the exact purpose of these two functions (they reset the saved weapon stats).
- So a claimed slot is persisted as the string `eINVENTORY_ITEM_DLC_NN`. It must map to the **same mod item** across sessions, which the loader's `slots.ini` does. If the slot is reassigned, the save's quantity silently moves to the new owner. The mod weapon's PropertySet must exist before a save that references it is applied, otherwise it is just dropped (no crash).

## 6. Minimal hook set (all fallback-only, additive)

| # | GOG RVA | First 14 bytes | Signature (MS x64) | Fallback rule |
|---|---|---|---|---|
| a1 (already in loader) | **0x1EA060** `qPropertySet::Get<qSymbol>` | `44 89 44 24 18 48 89 54 24 10 48 89 4C 24` | `qSymbol* (qPropertySet* set, const qSymbol& name, uint32 depth)` | Enabled only while **0x5390E0** runs (`40 55 56 57 41 54 41 55 41 56 41 57 48 83`, `bool ItemProfiles_Init(void)`). If the original returns NULL, `set == manifest` and `name` is a claimed DLC slot, return the mod profile-set symbol. **The mod set must already exist**, otherwise 0x5390E0 aborts the remaining indices. |
| **a2 (NEW, required)** | **0x2710B0** `TracksEnum::ResolveBinding` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24` | `bool (TracksEnum* this, Binding* b)` with b: +0x10 uid, +0x14 value, +0x18 index, +0x1C aux | Call the original. If it returns false, `this == base+0x23B79B0` and `b->uid == ((u32*)(base+0x23B8540))[i]` for a claimed i in 184..208, set `b->value = i` (leave index/aux 0) and return true. This fixes `simObjectInventoryItem` (InventoryItemComponent), `AmmoInventoryItem` (FireModeInfo) and the UI and save users in one place. Install it before InitGameSystems; it also covers the pending-binding pass at 0x423DFF. |
| b icon | **0x5EA0F0** `GetInventoryItemIcon` | `FF C9 81 F9 9F 00 00 00 0F 87 28 05 00 00` (MinHook copies only `dec ecx; cmp ecx,0x9F`, 8 bytes, so no relative instruction is relocated) | `bool (int item, const char** outPack, const char** outIcon)` | Call the original. If the item is a claimed slot and `*outPack == NULL` (stock default "Invalid"), set the mod icon name and pack path. Both must be static or persistent strings. |
| c text | **0xA28280** `UIGfxTranslator::GetString` | `48 89 5C 24 20 89 54 24 10 55 56 57 41 54` | `const char* (UIGfxTranslator* this, uint32 keyUidUpper)` | Call the original. If it returns NULL, look up `keyUid` in the mod table, keyed by `qStringHashUpper32("KEY")` with no `$`, and return a persistent UTF-8 `char*`; otherwise return NULL. |

Optional alternative to a2: after 0x4230C0 returns, append the 25 DLC names to the inventory TracksEnum table. That needs engine qArray growth and touches a stock runtime table, so a2 is preferred.
Alternative to c: ship `Data\UI\Localization\<LANG>_<Mod>.bin` and call `loadDictionary` (0xA304B0) on the translator. That needs the dictionary .bin format (not researched).

## Not done / open
- The HUD site that feeds `slot+0x28` to LoadTexturePack, and how Flash binds the icon name: UNVERIFIED.
- The C++ consumer of the weapon `Description` property: UNVERIFIED.
- Weapon-wheel, shop and Equip paths were not re-traced for item-range checks. Every check seen so far is `0 < item < 0xD1`.
- The dictionary `.bin` format was not researched.
