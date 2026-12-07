# Agent Instructions for Building `sdmod` Add-Ons

Read this file before you create or modify a mod in this repository. Follow every rule in order.

## 1. Core Rules

- Keep every mod strictly additive. Do not edit stock `.bix`, `.big`, `.pck`, or `sdhdship.exe` files.
- Place all compiled mod assets under `Data\Mods\<ModName>\` with unique filenames and unique PropertySet names.
- Never reuse a stock resource path, stock UID, or stock PropertySet name. Both `sdpack.exe` and `dinput8.dll` reject collisions.
- Write all `SymbolUC` values in PropertySet XML files in UPPER CASE (for example, `<Property name="EntityType" type="SymbolUC">PROP</Property>`). Lowercase `SymbolUC` values fail to match TrueCrowd definitions and crash at spawn.
- Never list texture sets (`*_tsNNN`, `*_TS00`) in `preload=` inside `mod.ini`. Preload only model or rig `.perm.bin` files when required.
- Keep archive paths (`sdmod\mods\<id>\<stem>`) at 31 characters or fewer. Use a short stem (such as `a`) if `<id>` is long.
- Never change stock engine RVAs without byte-level verification against the target executable (`GOG CL492282` or `Steam v1.0`).

## 2. Read the Matching Specification First

Open the required specification in `specs/` and the closest worked example in `mods/` before writing any XML or running `sdpack.exe`:

| Mod Type | Required Specification | Worked Example |
|---|---|---|
| Civilian Vehicle | `specs/VEHICLE.md`, `specs/TRUECROWD.md` | `mods/citroen/` |
| Armed Vehicle | `specs/VEHICLE_WEAPONS.md`, `specs/VEHICLE.md` | `mods/tank/` |
| Firearm / Weapon | `specs/WEAPON_MODEL.md`, `specs/TRUECROWD.md` | `mods/mp40/` |
| NPC / Character | `specs/CHARACTER.md`, `specs/TRUECROWD.md` | `mods/soldier/` |
| Audio / Voice Bank | `specs/AUDIO.md` | `mods/mp40/`, `mods/soldier/`, `mods/tank/` |
| Animations / Movesets | `specs/ANIMATION.md` | `mods/expanded_movesets/`, `mods/citroen/` |
| Runtime Patch / Config Mod | `DESIGN.md`, `addr/GOG_MAP.md` | `mods/spatch/`, `mods/qol_fixes/`, `mods/cut_content/` |

## 3. Standard Mod-Building Workflow

1. Create a workspace folder outside the game directory with a lowercase ID (`^[a-z0-9][a-z0-9_.-]{0,62}$`).
2. Compile 3D models, rigs, icons, or Wwise sound banks into `src\Data\Mods\<ModName>\` using `sdpack.exe`:
   - Firearm: `sdpack.exe weapon-model <gun.glb> --name <RIGNAME> --path "Data\Mods\<Mod>\<Name>" --rig-from <STOCK_RIG> --game "<game>"`
   - Civilian vehicle: `sdpack.exe vehicle-model <car.glb> ... --game "<game>"`
   - Armed vehicle: `sdpack.exe armed-vehicle-model <tank.glb> ... --game "<game>"`
   - Character / NPC: `sdpack.exe character-model <char.glb> ... --game "<game>"`
   - HUD icon: `sdpack.exe ui-icon <icon.png> ... --game "<game>"`
   - Audio / voice bank: `sdpack.exe audio-bank <audio.json> --out <mod.bnk> --game "<game>"`
3. Author PropertySet XML files beside `mod.ini`. Derive from a stock `<Parent>` PropertySet and override only changed fields.
4. Write `mod.ini`:
   - Set `[mod]` keys (`id`, `name`, `description`, `archive`, `propertysets`, and `requires` if needed).
   - Add `[truecrowd]` and `[truecrowd:<path>]` sections for any new meshes or texture sets.
   - Add `[items]`, `[icons]`, `[strings]`, `[weapon.*]`, `[vehicle.*]`, `[vehweapon.*]`, `[npc.*]`, `[actiontree]`, `[clipswap]`, or `[audio]` sections as required.
5. Add a 16:9 `thumbnail.jpg` (720x405 recommended) beside `mod.ini`.
6. Pack and verify the archive:

```powershell
sdpack.exe pack .\src --name "sdmod\mods\<id>\<stem>" --mod <id> --out .\build --game "<game>"
sdpack.exe verify .\build\<stem>.bix --game "<game>"
```

7. Confirm the packer prints `SDPACK_VERIFY PASSED`. Do not ship an archive that fails verification.
8. Package the final release ZIP and test import through `SdmodManager.exe`:

```powershell
& "<game>\sdmod\SdmodManager.exe" --package "<game>" "<project_dir>" "<out.zip>"
& "<game>\sdmod\SdmodManager.exe" --import "<game>" "<out.zip>"
```

9. If you modify `loader/src/`, compile with `loader\build.cmd` and require zero errors and zero warnings.
10. After testing in game, inspect `<game>\sdmod\sdmod.log` for mount, XML, TrueCrowd, audio, or crash entries before declaring the mod complete.

## 4. Verification Checklist

- `SDPACK_VERIFY PASSED` on every generated `.bix` / `.big` archive.
- `mod.ini` passes `SdmodManager.exe --import` with zero errors.
- All `SymbolUC` XML properties use UPPER CASE strings.
- All dependencies are listed under `requires=` in `[mod]`.
- `thumbnail.jpg` or `thumbnail.png` exists beside `mod.ini`.
- No stock game files were modified.
