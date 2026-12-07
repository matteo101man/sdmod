# sdmod — additive mod/DLC toolkit for Sleeping Dogs: Definitive Edition

Target: the shipping game (`sdhdship.exe`, GOG build CL492282; Steam v1.0 also supported via the
same address table). Rule: **mods only add**. No stock file, uid, PropertySet or item is ever
replaced; the packer and the loader both refuse collisions.

Built by merging and extending the SDmodding tools (`upstream/`, cloned 2026-11-29) with the
format readers of the Rust port (`D:\Games\gamesfordecomp\ports\sleepingdogs\crates\sd-data`).

## Pieces

| piece | from | what we add |
|---|---|---|
| `loader/` dinput8 proxy DLL | FileRedirector (hooks), LotusPatch (dinput8 proxy, PropertySet edits), SDK headers | per-build address table (Steam RVAs + GOG), mounts mod archives, registers new content from manifests, chain-loads `plugins\*.dll` so LotusPatch-style plugins still work |
| `sdpack` CLI | BigFileSystem (format), ModelScriber / TextureScriber (writers), PermToFBX + sd-data (readers) | `.big/.bix` writer, glb → model perm.bin, png → texture perm.bin, manifest → PropertySet, collision check vs stock indices, read-back validation |
| `addr/` | `scripts/rvamap.py`, `common_delta.py`, `dis.py` | Steam→GOG function map, each entry verified by disassembly |

## Runtime flow (as built, loader/src)

1. `dllmain.cc`: dinput8 proxy -> `game.cc` DetectBuild (GOG: timestamp 0x543D6BB0 + export dir
   0x201D660; Steam: SDK check) -> `mods.cc` reads `sdmod\mods\*\mod.ini` -> `hooks.cc`.
2. Hook `LoadBigFileIndex` (GOG 0x22AC20): after the first stock index, mount each mod `.bix`.
3. Hook `InitGameSystems` (GOG 0x421710, called once with no args from 0xA40509): after it
   returns, `content.cc` refuses any mod set name that already exists, loads the mod's XML through
   the engine's `PropertySetManager::NewLoadXML` (GOG 0x1FA310) and calls
   `AddWeaponTypeInfosForPropertySet` (GOG 0x521710) per declared weapon.
4. Hook GameStateInGame slot 2 (GOG 0x411670, per frame, game thread): F8 spawns the next mod
   weapon in front of the player via `SpawnObject(name, set, xform)` (GOG 0x5B73A0).
5. Every target is prologue-checked; a mismatch disables just that feature (logged in
   `sdmod\sdmod.log`).

Content format: PropertySets are authored as engine-format XML (same element names as the
community GlobalProperties dumps; root `<PropertySet name=...>`), deriving from a stock set via
`<Parent>`. Model/texture files are compiled by `sdpack weapon-model` (spec: specs/WEAPON_MODEL.md).
A weapon gets its own rig copy (`MP40001` = SMG45001 bones + bind pose, new ModelMap uids)
because parts bind to rig bones by model uid; that keeps stock animations without reusing uids.

## Original plan (loader)

1. `DllMain` (dinput8 proxy) → identify exe build (PE timestamp + checks) → pick address table; unknown build = do nothing.
2. Hook the point after the stock `.bix` files are mounted; for each `mods\<id>\mod.toml`:
   `BigFileSystem::LoadBigFileIndex("mods\<id>\<id>.bix")` (engine-native mount; archive holds only new uids).
3. After PropertySets are loaded (`PropertySetManager` ready): for each declared weapon
   `CreateOrFindPropertySet(new name)` → `AddParent(base)` → set overrides (Model ResourceList, stats,
   description) → `SimObjectWeaponPropertiesComponent::AddWeaponTypeInfosForPropertySet` (table cap 120).
4. Resources (model/texture perm.bin) stream on demand through the normal DataStreamer path,
   found by uid in the mounted mod index.
5. Spawning: debug hotkey/console spawns the weapon pickup at the player; later: loadout/shop hooks.

## Content model: "derive from a stock item"

A mod declares `base = "object-physical-weapon-firearm-smg-45cal"` and overrides only what differs.
Everything else (rig, anim banks, ammo item, sounds, ActionTree branches) is inherited, not copied.
New weapons share an existing `eINVENTORY_ITEM` ammo/item enum (compiled into the exe) until an
enum-extension hook exists.

## First test: MP40

- mesh + textures: `SaboteurDecompMod\bevy_saboteur\assets\weapons\mp40.glb` (from GB_WP_GermanMP40.msh)
- base: `smg-45cal` (rig `SMG45001`: Grip R Hand, Muzzle, clip bone); stats from Saboteur `WP_MG_MP40`
- anims: stock SMG banks first; later retarget Saboteur `Weapon_SMG_mp40_reload` to Bip01
- archive: `mods\mp40\mp40.big/.bix`, model path `Data\Mods\MP40\MP40.perm.bin` (+ `.temp.bin`)

## Address facts (GOG vs Steam v1.0)

- SDK `IsValidExecutable` fails on GOG (`[0x201D59C]` = 0x65436565); .rdata shifted ~+0xD0.
- .text shift is piecewise: +0x150 around 0x2299xx–0x22Cxxx (FileRedirector's 4 hooks, unique
  match within ±0x3000, verified: 0x2299E0 = GetFileInfoFromBigFile, 0x22C940 = ReadEntireFile),
  +0x140 around 0x4A2xxx–0x4A5xxx, +0xD0 around 0x4BDxxx, +0x260 around 0x52xxxx–0x56xxxx.
