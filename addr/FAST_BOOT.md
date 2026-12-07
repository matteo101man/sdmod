# Fast boot on GOG `sdhdship.exe` (CL492282)

This is implemented in `loader/src/fastboot.cc` as `sdmod::InstallFastBoot()`. Call it after `DetectBuild()` and `MH_Initialize()`.

It is off unless enabled in `sdmod\sdmod.ini`:

```ini
[boot]
skip_intro=1        ; legal screen, intro movie, press start, autosave notice -> main menu
autoload=1          ; main menu -> Continue -> free roam
autoload_slot=auto  ; auto | autosave | 1..4
```

All changes are in memory: three byte patches (each checked against its original bytes first) and up to three MinHook hooks (each checked against its prologue by `Resolve`).

No game file is written. The feature runs only on GOG CL492282 (PE timestamp 0x543D6BB0, export dir 0x201D660). On other builds it logs a line and does nothing.

No Steam exe was available, so the Steam-side bytes are inferred from LotusPatch's patch bytes and the GOG layout.

## 1. Skip intro: byte patches (LotusPatch `skipintroscreens.hh`)

| # | LotusPatch label | Steam RVA | GOG RVA | Δ | GOG original | Patch | Effect / evidence |
|---|---|---|---|---|---|---|---|
| P1 | Legal Screen | 0x420C82 | **0x420F22** | +0x2A0 | `0F 85 37 01 00 00` (`jne 0x42105F`) | `E9 38 01 00` → `E9 38 01 00 00 \| 00` | Same target, 0x420F22+5+0x138 = 0x42105F, and the 6th byte is dead. Function 0x420980: Boot texture pack, then `LEGAL_%s_SCREENENGLISH_US/EU(_SD)` and `LEGAL_ESRB_*` texture packs, then `cmp byte [0x23E54B2],0; jne` around the legal display loop (0x420F28–0x42105E, 1000-iteration wait with LoadingAnimation). LotusPatch's 4 bytes turn exactly a `jne rel32 = 0x137` into `jmp`, which proves the Steam site has the same 6-byte jcc. |
| P2 | PlayDemo | 0x5F3FC3 | **0x5F4163** | +0x1A0 | `48 8B 15 F6 A3 A9 01` (`mov rdx,[0x208E560]` = `Data\Movies\HK_Intro_Video_Console.bk2`) | `EB 4E` | Function 0x5F4140 = Splash::PlayIntroMovie (state=1, `MoviePlayer::Stop(+0xA0)`, set file, volume, then tail `jmp 0x607500(this,0)`). The jump goes to 0x5F41B3 = `xor edx,edx` before that tail, so the movie is never opened. Neighbours are Steam PlayOutro 0x5F4030 → GOG 0x5F41D0 (sets MainMenu mState=9) and PlayPdaClick 0x5F4090 → 0x5F4230 (`play_pda_click`), so the delta is +0x1A0. Site +0x23 and target +0x73 fall on instruction boundaries. |
| P3 | PlaySplash | 0x5F4123 | **0x5F42C3** | +0x1A0 | `48 8B 15 A6 A2 A9 01` (`mov rdx,[0x208E570]` = `Data\Movies\FE_Press_Start_Loop.bik`) | `EB 67` | Function 0x5F42A0 = Splash::PlayPressStartLoop (state=3). The jump lands on the 0x5F432C epilogue (`add rsp,0x20; pop rdi; ret`). It skips opening the bik, `0x607500(this,1)` (shows `SPLASH_PRESS_START_PC`) and `+0x94 = 0`. rbx is still unchanged at the site, so skipping its restore is harmless. |
| — | (splash update) | 0x63FE9C `E9 82 00`, 0x63FEB8 `EB 69`, 0x63FED2 `EB 4F` | **not ported** | — | — | — | All three Steam sites jump to the same address, 0x63FF23, which is the update tail (`UIScreen::update`). The GOG `UIHKScreenSplash::update` 0x63FFB0 is compiled as a jump table, and its tail is 0x64010E. The closest GOG analogues are 0x640023 (`jbe`, state 1 movie done), 0x64003F (`jbe`, state 2) and 0x64006C (`jbe`, state 3 attract timeout back to the intro). The first two are 0x1C apart, as in Steam, but the third is not. They are not applied. The splash hook below replaces them. |

## 2. Skip intro: splash state machine (hook)

`UIHKScreenSplash` (vtable 0x17E0608; `init` 0x636700, `update` **0x63FFB0**, `handleMessage` 0x62C1E0) keeps `mState` at +0x90:

| state | update | handleMessage |
|---|---|---|
| 1 intro movie | movie flag `[+0xD8]&1` → 2 | ACCEPT or another button → 2 |
| 2 | flag → PlayPressStartLoop (3) | button → 3 |
| 3 press start | timer, then replays the intro | `BUTTON_START_PRESSED`/`BUTTON_ACCEPT_PRESSED` → set active controller from msg+0x3C (mask 1/2/4/8) → 4 |
| 4 | 0x5D70A0: GSL 0x4AEF60 → 6 | |
| 6 | GSL op idle → 0x5F0C10 → 5 | |
| 5 | GSL op idle and `[0x2431090]==0` → `[0x23F670D]=1`, 0x431BE0(), push `DialogBox` `$COMMON_TRC_AUTOSAVE_PC` (0x61F840), state 8, `[0x2430FB8]=1` | |
| 8 | | `DIALOG_OK_AUTOSAVE` → **0x5D7C70** (state 11, stop movie, pop, push `MainMenu`, or `Options_Calibration` when options are not loaded) |

The hook is on `update` 0x63FFB0. The prologue is `40 53 48 83 EC 30 48 8B D9 48 8B 0D`. It runs before the original and only when the splash is the top screen:
- **State 1 or 2:** call `MoviePlayer::Stop(this+0xA0)` (0x221420), then set state 3.
- **State 3:** `handleMessage(this, *(u32*)0x2432074 BUTTON_START_PRESSED, fakeMsg{+0x10 id, +0x3C = 1})`. This uses the game's own start path, including controller setup.
- **State 5:** run the original case-5 body without pushing the dialog, then call 0x5D7C70(this). That is what the dialog's OK triggers.

Message ids are runtime `qStringHashUpper32` globals. The ids were found from their static initialisers, for example 0x156A9A0 → `BUTTON_START_PRESSED` → 0x2432074, 0x156AE60 → `DIALOG_OK_AUTOSAVE` → 0x2431198, and 0x156BE00 → `memcard_continue` → 0x2433240.

## 3. Auto-continue

`UIHKScreenMainMenu` (RTTI vtable 0x17DFD98; `init` 0x632A20, `update` **0x63DF20**, `handleMessage` **0x624B10** = slot 4). The field offsets agree with SDK `uihkscreenmainmenu.hh` and the code:

| field | offset | evidence |
|---|---|---|
| mContinueEnabled | +0x240 | cleared in 0x5D6520; refresh gate at 0x625690 |
| mHeaderInfo | +0x278 | |
| mFlowList[3] | +0x288 | |
| mCurrentFlowToCheck | +0x294 | update: `<3` means start a header load (0x5D4DC0) |
| mIsLoadingSaveGame | +0x298 | |
| mIsContinue | +0x299 | read by 0x5D73B0 |
| mIsTransitionToGame | +0x29A | |
| mFlowForContinue | +0x29C | newest header timestamp, set in 0x5D6520 |
| mState | +0x2A0 | PlayOutro sets 9 = STATE_OUTRO |

**What Continue does.** `handleMessage` in STATE_MAIN, when `[+0x138] <= 1` and msg == `*(u32*)0x2433240` (`memcard_continue`), goes through 0x62514B.

The gate there always passes, because 0x700D80 is `mov al,1; ret`. Then:
1. Set mIsTransitionToGame.
2. GSL 0x497DD0().
3. `GameSaveLoad::SetActiveFlow(&mFlowForContinue)` (0x4BB7D0; Steam 0x4BB700).
4. `ProgressionTracker::SetActiveFlow` (0x4BB920; instance 0x4AB870).
5. `GameSaveLoad::LoadHeaders` (0x4AD720).
6. Set mIsContinue=1 and mState=3.

The menu's own state machine then finishes the load:
1. State 3: on header-loaded msg 0xEBC0A5F9, if `GetMostRecentSlot` != -1, show `$COMMON_LOADING` and go to state 2.
2. Update in state 2: when `GameSaveLoad::IsIdle` (0x4ACBF0), call `0x4AE710(gsl, GetMostRecentSlot())` (LoadGame) and go to state 6.
3. State 6: on msg 0x5C82C6DD, PlayOutro 0x5F41D0 runs and the state becomes 9. On 0x4EE29311 (failure) the state goes back to 1.
4. State 9: on `OUTRO_COMPLETE`, 0x5D73B0 starts the game with mFlowForContinue and the state becomes 10.

**Trigger.** A MinHook on `update` 0x63DF20 (prologue `40 57 48 83 EC 50 48 C7 44 24 30 FE FF FF FF`) runs after the original. The conditions are:
- mState == 1
- mCurrentFlowToCheck >= 3
- mContinueEnabled
- `[+0x138] <= 1`
- the menu is the top screen (`getTopScreen` 0xA2BE30 on `*(void**)0x249C1C0`)
- `GameSaveLoad::IsIdle(Instance())`, where Instance is 0x4AB760 and returns 0x2409D30
- `GetMostRecentSlot != -1`

Once all of these have held for 30 consecutive frames, the hook calls `vtbl[4](this, *(u32*)0x2433240, &fakeMsg)` once, which is the same message the Continue item sends.

After the call:
- If mState is now 3, the request is in flight. A later state of 9 or 10 means done, and a return to 1 means it failed (logged).
- If mState is not 3, the hook retries up to 3 times and then gives up.

It never fires again in that session, so quitting to the menu later stays manual.

**Slot choice.** `GameSaveLoad::GetMostRecentSlot` is the leaf at 0x4A2190 (`33 D2 41 83 C9 FF 83 B9 A0 01 00 00 05`). It starts with the autosave (slot 4, header +0x1A0 state==5, timestamp +0x1A8). It then replaces it with any manual slot `0..m_iNumSlots(+0x28)-1` whose header (+0x60 + i·0x50) is VALID and strictly newer. So `auto` is exactly what Continue loads: newest of autosave and manual, within the newest flow.

GetGameSlotFullFilename (0x4A3500, Steam 0x4A33C0) builds the file name: slot 4 → `Save\HK Autosave%s Slot`, otherwise `Save\HK GameSlot%s %d` with slot+1, where `%s` is the flow postfix (G/N companions).

When `autoload_slot` is `autosave` (4) or `N` (N-1), 0x4A2190 is hooked. While the Continue is in flight, the hook returns that slot if its header is VALID and otherwise falls back with a log line. Its 5 callers are all in the main menu.

## Risks / unverified
- **Not run in-game.** The game was not launched for this work. Everything here is static analysis.
- **P1–P3:** the GOG original bytes are verified, and the semantics are inferred to match LotusPatch from layout. Steam's own bytes were not seen.
- **Splash sites 4–6** are deliberately not ported (see the table).
- **Fake UIMessage:** the splash state-3 handler reads only +0x3C, and the menu Continue path reads nothing from the message. A zeroed 0x100-byte buffer is passed with type 5, the id, and mask 1. Controller mask 1 → controller 0 is assumed to be correct for keyboard and mouse on PC.
- **Skipped autosave-notice dialog:** 0x5D7C70 also calls `0xA31540(mgr, this->uid)`, normally after the dialog closed. Calling it without the dialog is assumed to be a no-op pop.
- **First boot without options** goes to `Options_Calibration` instead of MainMenu, so autoload waits. The same applies to any modal prompt the front end raises (DLC, online).
- **Flow choice:** the newest flow wins (main, G, N). `autoload_slot=N` applies inside that flow.
- **Re-entrancy:** `handleMessage` is called from inside our update hook, after the original returns, on the UI thread. This is the same thread the input dispatch uses.
- **Splash re-entry:** the main menu inactivity timeout (0x63E1AC) returns to Splash. With skip_intro on, it skips straight back to the menu.
