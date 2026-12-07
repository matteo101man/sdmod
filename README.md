# sdmod — Additive Mod Toolkit for Sleeping Dogs: Definitive Edition

`sdmod` is an additive modding toolkit for *Sleeping Dogs: Definitive Edition* on Windows. It loads new vehicles, weapons, NPCs, voice banks, animations, gameplay systems, and engine fixes without modifying stock game archives or the game executable.

The toolkit includes:
- A `dinput8.dll` runtime loader (`loader/`)
- A Windows installer and desktop mod manager (`release/dist/SdmodSetup.exe`, `manager/`)
- A Rust resource packer and validator (`sdpack/`, `crates/sd-data/`)
- Nine ready-to-use example mods (`mods/`)
- File format specifications (`specs/`)

## Supported Game Builds

| Storefront | Build | Loader | Desktop Manager | In-Game Mod Manager |
|---|---|---|---|---|
| GOG | CL492282 | Supported | Supported | Supported |
| Steam | v1.0 | Supported | Supported | GOG only |

Windows 10 or Windows 11 (64-bit) is required. Every hooked engine function checks its target bytes before activation. If a signature does not match, the loader disables only that feature.

---

## Quick Installation

### Option 1: Windows Installer (Recommended)

1. Install *Sleeping Dogs: Definitive Edition* and launch it once.
2. Close the game.
3. Run [`release/dist/SdmodSetup.exe`](release/dist/SdmodSetup.exe).
4. Select the detected game folder, or click **Browse** and choose the folder that contains `sdhdship.exe`.
5. Click **Install toolkit**.
6. Click **Open manager** to start **Sleeping Dogs Mod Manager** (`sdmod\SdmodManager.exe`).

Setup copies `dinput8.dll` into the game folder and installs the manager, packer (`sdmod\tools\sdpack.exe`), documentation, and preview thumbnails into `sdmod\`. Stock game files and save files do not change.

### Option 2: PowerShell Script (Developers)

1. Build the loader with `loader\build.cmd`.
2. Run the install script from the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1 -Game "D:\Games\Sleeping Dogs Definitive Edition"
```

To install only selected mods, pass `-Only`:

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1 -Only tank,citroen,mp40,soldier,gore,expanded_movesets,spatch,qol_fixes,cut_content
```

---

## How to Add, Disable, and Remove Mods

Close the game before you add, enable, disable, or remove a mod.

### Add a Mod with the Desktop Manager

1. Open `sdmod\SdmodManager.exe` (or use the Start Menu shortcut **Sleeping Dogs Mod Manager**).
2. Click **Import ZIP** for a `.zip` package, or click **Import folder** for an extracted folder from this repository's `mods\` directory (for example, `mods\tank`).
3. Wait for the status bar to confirm the import.
4. Launch the game.

If a mod lists `requires=` in `mod.ini` (for example, `soldier` requires `mp40`), import and enable the required mod first.

### Add a Mod Manually

1. Open `<game>\sdmod\mods\`.
2. Copy the mod folder (containing `mod.ini` and its asset files) into `<game>\sdmod\mods\<mod_id>\`.
3. Launch the game.

### Disable or Enable a Mod

1. Open `sdmod\SdmodManager.exe`.
2. Select the mod in the list.
3. Click **Disable** to move the mod to `sdmod\mods-disabled\`, or click **Enable** to move it back to `sdmod\mods\`.

On GOG, you can also adjust live settings for supported mods from **Pause Menu -> Mod Manager**.

### Remove a Mod

1. Open `sdmod\SdmodManager.exe`.
2. Select the mod in the list.
3. Click **Remove**.

The manager moves the mod folder into `sdmod\mods-removed\` with a timestamp. To restore it later, click **Import folder** and select that folder. To delete it permanently, delete the folder from `sdmod\mods-removed\`.

### Uninstall the Loader

1. Close the game.
2. Run `SdmodSetup.exe`.
3. Select the game folder and click **Remove loader**.

This removes `dinput8.dll` and keeps your installed mods, settings, and tools in `sdmod\`. To remove `sdmod\` as well, delete the `sdmod` folder manually or run `install.ps1 -Uninstall`.

---

## Included Example Mods

All nine example mods live in `mods\` and are ready to import directly with **Import folder** in `SdmodManager.exe`.

| Mod ID | Category | Folder | Description |
|---|---|---|---|
| `tank` | Armed Vehicle | [`mods/tank`](mods/tank) | Drivable Panzer III with rotating turret, 5 cm explosive cannon, hull MG34, recoil animation, and custom Wwise audio bank. |
| `citroen` | Civilian Vehicle | [`mods/citroen`](mods/citroen) | Drivable Citroen 15-Six sedan with custom body and wheel models, left-hand-drive cabin, mirrored driver/passenger animations, and custom engine audio. |
| `mp40` | Firearm | [`mods/mp40`](mods/mp40) | MP40 submachine gun with custom model, removable magazine, animated bolt, HUD weapon icon, retargeted reload animations, and custom gunshot audio. |
| `soldier` | NPC + Voice | [`mods/soldier`](mods/soldier) | Spawnable Wehrmacht soldier with custom head and body meshes, MP40 loadout, combat AI, and a full German combat and reaction voice bank (`requires=mp40`). |
| `gore` | Gameplay / FX | [`mods/gore`](mods/gore) | Localized damage, blood effects, and dismemberment with 18 custom gib models, Havok collision hulls, gore sound bank, and live in-game settings. |
| `expanded_movesets` | Combat System | [`mods/expanded_movesets`](mods/expanded_movesets) | Expanded unarmed melee overhaul with clinches, rear holds, struggle mechanics, slams, suplexes, counters, sprint dropkicks, spear tackles, dead-body carry with shoulder-anchored ragdoll physics, 4-style NPC combat movesets, native lock-on camera with 360-degree strafing, and HUD prompts. |
| `spatch` | Engine Patch | [`mods/spatch`](mods/spatch) | Engine stability fixes, high-FPS support, AgX tonemapping, graphics controls, raw mouse input, and gameplay options editable in-game. |
| `qol_fixes` | Bug Fixes | [`mods/qol_fixes`](mods/qol_fixes) | Repairs NPC lower-body bullet pass-through hitboxes and fixes the forearm seam on Wei's blue jacket. |
| `cut_content` | Restoration | [`mods/cut_content`](mods/cut_content) | Restores unused Hitman contracts, VIP deliveries, girlfriend dates, bonus jobs, cut weapons, cut vehicles (including `hearse01.xml`), and ambient voice lines. |

### Spawning Example Mods In-Game

- Press **F8** to spawn the next registered mod weapon (`mp40`) in front of the player.
- Press **F9** to open the spawn menu or cycle registered mod vehicles (`tank`, `citroen`) and NPCs (`soldier`).
- Inside the **Panzer III**, press **X** or **Middle Mouse** to switch between the 5 cm cannon and the hull MG34.
- Open **Pause Menu -> Mod Manager** (GOG) to configure live options for `expanded_movesets`, `gore`, `spatch`, `qol_fixes`, and `cut_content`.

### Expanded Movesets Controls

| Action | Keyboard + Mouse | Gamepad |
|---|---|---|
| Light Combo (4-hit) | `LMB` | `X` |
| Heavy / Finisher / Dropkick | `Q`, `V`, `Mouse4`, or Hold `LMB` | `RB` or Hold `X` |
| Lock-On + 360-Degree Strafe | Hold `RMB` + `WASD` | Hold `LT` + Left Stick |
| Counter / Parry Window | Tap `RMB` or `C` | Tap `LT` or `Y` |
| Front Clinch / Rear Grab | `F` (front or behind) | `RT` or `B` |
| Spear Tackle | `Space` / `Shift` + `WASD` + `F` | `A` + Move + `RT` |
| Quick Throw | `R` | `B` (in clinch) |
| Clinch Strike / Slam / Spin / Release | `LMB` / `Q` / `F` / `R` / `RMB` / `C` / `E` | `X` / `RB` / `RT` / `B` / `Y` |
| Overpower Struggle (in clinch) | Tap `Space` or `Shift` | Tap `A` |
| Pick Up Dead Body | `G` (or Hold `E`) near corpse | Hold `X` or `B` |
| Throw / Put Down / Drop Carried Body | `LMB` / `E` / `G` | `X` / `B` / `Y` |

---

## How to Create a New Mod

1. Open `SdmodManager.exe` and click **Create mod**.
2. Enter a lowercase mod ID (for example, `my_car`) and select a workspace folder outside the game directory.
3. Edit the generated `mod.ini` file to set the name, description, PropertySet XML files, and sections.
4. Add a `thumbnail.jpg` or `thumbnail.png` preview image (16:9, such as 720x405) beside `mod.ini`.
5. Place compiled game resources under `src\Data\Mods\<mod_id>\`. Use unique file paths and unique PropertySet names so nothing collides with stock data.
6. Click **Build mod ZIP** in `SdmodManager.exe` and select your project folder. The manager runs `sdpack.exe` to pack `src\`, validates the archive and XML references, and outputs an importable `.zip`.
7. Import the `.zip` and check `<game>\sdmod\sdmod.log` after launching the game.

### Packing Archives from the Command Line

Use `sdpack.exe` (installed at `<game>\sdmod\tools\sdpack.exe` or built at `target\release\sdpack.exe`):

```powershell
sdpack.exe pack .\src --name "sdmod\mods\my_car\my_car" --mod my_car --out .\build --game "D:\Games\Sleeping Dogs Definitive Edition"
sdpack.exe verify .\build\my_car.bix --game "D:\Games\Sleeping Dogs Definitive Edition"
```

Note: Keep `SymbolUC` values in PropertySet XML files in UPPER CASE (for example, `PROP`). The game XML loader hashes text as written, while stock data stores `SymbolUC` as uppercase CRC32.

See [`docs/GETTING-STARTED.html`](docs/GETTING-STARTED.html) and the format documents in [`specs/`](specs/) for complete file-format details:

| Specification | Topic |
|---|---|
| [`specs/VEHICLE.md`](specs/VEHICLE.md) | Vehicle PropertySets, rigs, wheels, collision, TrueCrowd, and spawning |
| [`specs/VEHICLE_WEAPONS.md`](specs/VEHICLE_WEAPONS.md) | Vehicle-mounted turrets, cannons, hull MGs, and explosions |
| [`specs/WEAPON_MODEL.md`](specs/WEAPON_MODEL.md) | Weapon models, rigs, UVNT meshes, textures, and item slots |
| [`specs/CHARACTER.md`](specs/CHARACTER.md) | Character meshes, skinning, TrueCrowd head/body slots, and NPCs |
| [`specs/ANIMATION.md`](specs/ANIMATION.md) | Animation banks, clip swapping, and retargeting |
| [`specs/AUDIO.md`](specs/AUDIO.md) | Custom Wwise sound banks, weapon switches, and voice dialogue maps |
| [`specs/TRUECROWD.md`](specs/TRUECROWD.md) | TrueCrowd database registration and donor cloning |

---

## Repository Structure

| Path | Contents |
|---|---|
| `loader/` | C++17 `dinput8.dll` proxy loader, runtime hooks, MinHook, and `build.cmd` |
| `manager/` | C# Windows desktop Setup and Mod Manager (`Program.cs`, `Files.cs`) |
| `sdpack/` | Rust CLI packer, model compilers, audio bank builder, and archive verifier |
| `crates/sd-data/` | Rust library for *Sleeping Dogs: Definitive Edition* archive and resource formats |
| `mods/` | Nine ready-to-import example mods |
| `release/` | Installer build script (`build-setup.ps1`), test suite (`test-toolkit.ps1`), and `dist/SdmodSetup.exe` |
| `docs/` | HTML quick-start guide and minimal starter example (`example_taxi`) |
| `specs/` | Byte-level engine format documentation |
| `addr/` | Steam and GOG address tables |
| `tools/permdump/` | Utility to inspect `.perm.bin` files and skeletons |
| `install.ps1` | Command-line install and uninstall script |

---

## Building from Source

### Prerequisites

- Windows 10 or Windows 11 (x64)
- Visual Studio 2022 with Desktop Development with C++ (MSVC x64)
- Rust toolchain (`cargo`, Rust edition 2024)
- .NET Framework 4.x (`csc.exe` is included with Windows)

### Build Commands

1. Build the C++ loader (`loader\build\dinput8.dll`):

```cmd
loader\build.cmd
```

2. Build the Rust packer (`target\release\sdpack.exe`):

```cmd
cargo build --release --manifest-path sdpack\Cargo.toml
```

3. Build the standalone installer (`release\dist\SdmodSetup.exe`):

```powershell
powershell -ExecutionPolicy Bypass -File release\build-setup.ps1
```

4. Run the automated verification suite against a local game folder:

```powershell
powershell -ExecutionPolicy Bypass -File release\test-toolkit.ps1 -Game "D:\Games\Sleeping Dogs Definitive Edition"
```

---

## Troubleshooting

- **Setup reports an unsupported build:** Confirm that you selected *Sleeping Dogs: Definitive Edition* and that `sdhdship.exe` is the original GOG CL492282 or Steam v1.0 executable.
- **Another `dinput8.dll` blocks setup:** Move the existing `dinput8.dll` out of the game folder before running Setup. To chain-load another DLL plugin, place it in `sdmod\plugins\`.
- **A mod does not load:** Check `<game>\sdmod\sdmod.log` for missing archives, XML errors, or unmet `requires=` dependencies.
- **Permission error during install:** Close the game. If the game is installed inside `Program Files`, run `SdmodSetup.exe` or `SdmodManager.exe` as administrator.
