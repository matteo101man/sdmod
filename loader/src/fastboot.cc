// sdmod fast boot (testing aid). Everything is in-memory; no game file is touched.
//
//   sdmod\sdmod.ini
//     [boot]
//     skip_intro=1        ; legal screen, intro movie, "press start", autosave notice -> main menu
//     autoload=1          ; main menu -> Continue (newest save) -> free roam
//     autoload_slot=auto  ; auto | autosave | 1..4  (slot inside the flow Continue picked)
//
// GOG CL492282 only; every address and its evidence is in addr/FAST_BOOT.md. On any other build,
// or when a byte/prologue check fails, the affected part logs and stays off.
//
// skip_intro
//   * byte patches P1..P3: GOG equivalents of LotusPatch skipintroscreens sites 1..3
//     (legal screen loop, intro movie load, press-start movie load).
//   * hook UIHKScreenSplash::update (vtable slot 3): drives the splash state machine the way
//     player input would (state 1/2 -> 3, BUTTON_START_PRESSED in 3, and in state 5 does what the
//     "autosave notice" dialog OK does without pushing the dialog). LotusPatch sites 4..6 (Steam
//     splash update) are NOT ported: the GOG update is a jump table and they do not line up.
// autoload
//   * hook UIHKScreenMainMenu::update (vtable slot 3): once the menu is idle in STATE_MAIN with
//     Continue enabled, call its own handleMessage(memcard_continue) -- the exact message the
//     Continue item sends; the menu's state machine then loads the save and starts the game.
//   * hook GameSaveLoad::GetMostRecentSlot only when autoload_slot != auto.
#include "engine.hh"
#include "content.hh"
#include "incheon_intro.hh"
#include "incheon_render.hh"
#include "npcspawn.hh"
#include "spawnmenu.hh"
#include "modmenu.hh"
#include <cstdio>
#include <vector>
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

namespace sdmod
{
    uint32_t Hash32(const char* s);
    bool RedeployIncheonPlayer();
    namespace
    {
        // ---- addresses (GOG CL492282 RVAs; Steam column 0 = not mapped) -------------------------
        // hooked functions, prologue-checked by Resolve()
        constexpr Func kSplashUpdate   = { "UIHKScreenSplash::update",   0, 0x63FFB0, "40 53 48 83 EC 30 48 8B D9 48 8B 0D" };
        constexpr Func kMainMenuUpdate = { "UIHKScreenMainMenu::update", 0, 0x63DF20, "40 57 48 83 EC 50 48 C7 44 24 30 FE FF FF FF" };
        constexpr Func kMenuInit = { "UIHKScreenMainMenu::init", 0, 0x632A20, "40 53 55 56 57 41 56 48 81 EC E0 00 00 00" };
        constexpr Func kMenuMessage = { "UIHKScreenMainMenu::handleMessage", 0, 0x624B10, "48 8B C4 55 56 57 41 54 41 55 41 56 41 57" };
        constexpr Func kPauseMessage = { "UIHKScreenPauseMenu::handleMessage", 0, 0x628BC0, "48 89 5C 24 10 48 89 6C 24 18 57 48 83 EC 30 48" };
        constexpr Func kPauseDisplayInfo = { "UIHKScreenPauseMenu::DisplayInfo", 0, 0x5DA7A0, "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D 68 88" };
        constexpr Func kPushScreenPack = { "UIGfxTexturePackManager::PushScreen", 0, 0x5C1AF0, "48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 48 83" };
        constexpr Func kLoadingInit = { "UIHKScreenLoading::init", 0, 0x632780, "48 8B C4 55 48 8D 68 A1 48 81 EC C0 00 00 00 48" };
        constexpr Func kScaleformInvoke = { "Scaleform::GFx::Movie::Invoke", 0, 0x8E6750, "48 8B 49 18 4C 8B 11 49 FF A2 C0 01 00 00 CC CC" };
        constexpr Func kGetList = { "qPropertySet::Get<qPropertyList>", 0, 0x1E9ED0, "44 89 44 24 18 48 89 54 24 10 48 89 4C 24 08" };
        constexpr Func kGetString = { "qPropertySet::Get<char>", 0, 0x1E9BA0, "44 89 44 24 18 48 89 54 24 10 48 89 4C 24 08" };
        constexpr Func kSetSaveFlow = { "GameSaveLoad::SetActiveFlow", 0, 0x4BB7D0, "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF" };
        constexpr Func kAssignString = { "qString::Set", 0, 0x17CA30, "48 83 EC 38 48 85 D2 74 29" };
        constexpr Func kMostRecentSlot = { "GameSaveLoad::GetMostRecentSlot", 0, 0x4A2190, "33 D2 41 83 C9 FF 83 B9 A0 01 00 00 05" };
        // called functions (prologue-checked too)
        constexpr Func kSplashFinish   = { "UIHKScreenSplash::FinishToMainMenu", 0, 0x5D7C70, "40 53 48 83 EC 20 48 8B D9 C7 81 90 00 00 00 0B 00 00 00" };
        constexpr Func kMoviePlayerStop= { "MoviePlayer::Stop", 0, 0x221420, "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF" };
        constexpr Func kAutosaveNotice = { "AutosaveNoticeShown", 0, 0x431BE0, "48 83 EC 38 0F B6 05" };
        constexpr Func kGslInstance    = { "GameSaveLoad::Instance", 0, 0x4AB760, "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 8B 05" };
        constexpr Func kGslIsIdle      = { "GameSaveLoad::IsIdle", 0, 0x4ACBF0, "83 79 58 00 74 03 32 C0 C3" };
        constexpr Func kGetTopScreen   = { "UIScreenManager::getTopScreen", 0, 0xA2BE30, "48 8B 41 08 33 D2 48 83 E8 08 48 3B C1 48 0F 44 C2 C3" };
        // globals (.data/.bss, GOG RVAs)
        constexpr uint32_t kUIScreenManagerPtr  = 0x249C1C0; // UIScreenManager* (same as Steam SDK)
        constexpr uint32_t kMsgButtonStart      = 0x2432074; // u32 = qStringHashUpper32("BUTTON_START_PRESSED")
        constexpr uint32_t kMsgMemcardContinue  = 0x2433240; // u32 = qStringHashUpper32("memcard_continue")
        constexpr uint32_t kSaveBusyCounter     = 0x2431090; // u32, splash waits for 0
        constexpr uint32_t kAutosaveFlagA       = 0x23F670D; // u8, set to 1 before 0x431BE0 (splash case 5)
        constexpr uint32_t kAutosaveFlagB       = 0x2430FB8; // u8, set to 1 after the notice is pushed

        // object offsets
        constexpr uint32_t kSplashState   = 0x90;   // UIHKScreenSplash::mState
        constexpr uint32_t kSplashMovie   = 0xA0;   // MoviePlayer
        constexpr uint32_t kMenuWidgetSt  = 0x138;  // MainMenu: handleMessage ignores menu items when > 1
        constexpr uint32_t kMenuContinueOn= 0x240;  // UIHKScreenMainMenu::mContinueEnabled
        constexpr uint32_t kMenuFlowCheck = 0x294;  // mCurrentFlowToCheck (3 == done)
        constexpr uint32_t kMenuState     = 0x2A0;  // mState
        constexpr uint32_t kGslOperation  = 0x5C;   // GameSaveLoad::mOperation (0 == none)
        constexpr uint32_t kGslNumSlots   = 0x28;   // mFlowSettings.m_iNumSlots
        constexpr uint32_t kGslHeaders    = 0x60;   // m_GameSlotHeaderInfo[8], stride 0x50, +0 m_State
        constexpr int      kHeaderValid   = 5;      // SAVE_GAME_HEADER_STATE_VALID
        constexpr int      kSlotAutosave  = 4;      // GAMESLOT_AUTOSAVE

        // splash states (from update/handleMessage jump tables)
        enum { SPL_INTRO_MOVIE = 1, SPL_MOVIE_DONE = 2, SPL_PRESS_START = 3, SPL_START_PRESSED = 4,
               SPL_WAIT_AUTOSAVE_NOTICE = 5, SPL_LOAD_OPTIONS = 6, SPL_NOTICE_SHOWN = 8, SPL_EXIT = 11 };
        // main menu states (SDK UIHKScreenMainMenu::eState)
        enum { MM_MAIN = 1, MM_WAIT_TO_CONTINUE = 2, MM_WAIT_HEADERS_CONTINUE = 3, MM_WAIT_GAME_LOAD = 6,
               MM_OUTRO = 9, MM_EXIT = 10 };

        // byte patches
        struct Patch
        {
            const char* name;
            uint32_t steam;      // documentation only (LotusPatch site)
            uint32_t gog;
            uint8_t orig[8]; uint8_t origLen;
            uint8_t patch[8]; uint8_t patchLen;
        };
        constexpr Patch kPatches[] = {
            // jne +0x137 (skip legal loop when flag set) -> jmp +0x138 (same target 0x42105F); byte 6 stays dead
            { "legal screen",        0x420C82, 0x420F22, { 0x0F, 0x85, 0x37, 0x01, 0x00, 0x00 }, 6, { 0xE9, 0x38, 0x01, 0x00 }, 4 },
            // mov rdx,[movie path] -> jmp +0x4E to the PlayMovie(this,false) tail (no bk2 opened)
            { "intro movie",         0x5F3FC3, 0x5F4163, { 0x48, 0x8B, 0x15, 0xF6, 0xA3, 0xA9, 0x01 }, 7, { 0xEB, 0x4E }, 2 },
            // mov rdx,[movie path] -> jmp +0x67 to the epilogue (no bik opened, no press-start text)
            { "press-start movie",   0x5F4123, 0x5F42C3, { 0x48, 0x8B, 0x15, 0xA6, 0xA2, 0xA9, 0x01 }, 7, { 0xEB, 0x67 }, 2 },
        };

        // ---- types --------------------------------------------------------------------------
        using Update_t        = void(__fastcall*)(void* self, float dt);
        using HandleMessage_t = bool(__fastcall*)(void* self, uint32_t msgId, void* msg);
        using ThisVoid_t      = void(__fastcall*)(void* self);
        using Void_t          = void(__fastcall*)();
        using Instance_t      = void*(__fastcall*)();
        using ThisBool_t      = bool(__fastcall*)(void* self);
        using ThisPtr_t       = void*(__fastcall*)(void* self);
        using MostRecent_t    = int(__fastcall*)(void* gsl);

        Update_t gSplashUpdate, gMainMenuUpdate;
        MostRecent_t gMostRecent;
        ThisVoid_t gSplashFinish, gMovieStop;
        Void_t gAutosaveNotice;
        Instance_t gGslInstance;
        ThisBool_t gGslIsIdle;
        ThisPtr_t gGetTopScreen;

        using Init_t = void(__fastcall*)(void*, void*);
        using Property_t = void*(__fastcall*)(void*, const eng::qSymbol&, int);
        using FindSet_t = void*(__fastcall*)(const eng::qSymbol&);
        using Flow_t = void(__fastcall*)(void*, const eng::qSymbol&);
        using String_t = void(__fastcall*)(void*, const char*);
        using PushScreenPack_t = void(__fastcall*)(void*, const char*, const char*, void*, uint32_t);
        using ScaleformInvoke_t = bool(__fastcall*)(void*, const char*, void*, const void*, uint32_t);
        struct GFxValue {
            void* pPrev = nullptr;
            void* pNext = nullptr;
            void* pObjectInterface = nullptr;
            uint32_t type = 0;
            uint32_t pad = 0;
            union { const char* str; double num; bool b; } val{};
            uint64_t extra = 0;
        };
        static_assert(sizeof(GFxValue) == 0x30);
        Init_t gMenuInit, gLoadingInit;
        ThisVoid_t gPauseDisplayInfo;
        PushScreenPack_t gPushScreenPack;
        ScaleformInvoke_t gScaleformInvoke;
        HandleMessage_t gMenuMessage, gPauseMessage;
        Property_t gGetList, gGetString;
        FindSet_t gFindSet;
        Flow_t gSetSaveFlow;
        String_t gAssignString;
        bool gIncheonMenu, gIncheonLoading, gIncheonProbe, gIncheonEntryVisible, gModManagerPauseMenu;
        unsigned gIncheonProbeFrames, gIncheonProbeMode;
        uint32_t gIncheonMissionId, gIncheonFreeRoamId, gIncheonRedeployId, gIncheonRestartId, gModManagerId;
        bool gSkipIntro, gAutoload;
        int gForceSlot = -1;        // -1 auto, 4 autosave, 0..3 manual
        bool gOverrideActive;       // GetMostRecentSlot override window (Continue in flight)
        bool gAutoDone, gAutoFired;
        int gStableFrames, gMenuFrames, gFireAttempts;
        int gLastSplashState = -1;

        template <class T> T& At(void* p, uint32_t off) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(p) + off); }
        template <class T> T& G(uint32_t rva) { return *reinterpret_cast<T*>(Base() + rva); }

        // Fake UIMessage for handleMessage: the paths used only read +0x10 (id) and +0x3C (controller
        // mask, 1 = pad/keyboard 0). Zero-filled and generously sized.
        struct alignas(16) FakeMsg { uint8_t b[0x100]; };
        void MakeMsg(FakeMsg& m, uint32_t id)
        {
            memset(&m, 0, sizeof(m));
            *reinterpret_cast<uint32_t*>(m.b + 0x08) = 5;   // UICOMMAND_MESSAGE
            *reinterpret_cast<uint32_t*>(m.b + 0x10) = id;  // m_messageId
            *reinterpret_cast<uint32_t*>(m.b + 0x3C) = 1;   // controller mask -> controller 0
        }
        bool SendUiMessage(void* screen, uint32_t id)
        {
            FakeMsg m; MakeMsg(m, id);
            auto vt = *reinterpret_cast<void***>(screen);
            return reinterpret_cast<HandleMessage_t>(vt[4])(screen, id, &m);  // UIScreen::handleMessage
        }
        bool IsTop(void* screen)
        {
            void* mgr = G<void*>(kUIScreenManagerPtr);
            return mgr && gGetTopScreen(mgr) == screen;
        }

        void* Offset(void* field)
        {
            const auto delta = *static_cast<int64_t*>(field);
            return delta ? reinterpret_cast<void*>(reinterpret_cast<intptr_t>(field) + delta) : nullptr;
        }

        int64_t ToOffset(const void* field, const void* value)
        {
            return value ? reinterpret_cast<intptr_t>(value) - reinterpret_cast<intptr_t>(field) : 0;
        }

        void* __fastcall HookGetString(void* set, const eng::qSymbol& name, int depth)
        {
            void* value = gGetString(set, name, depth);
            static const eng::qSymbol slots{Hash32("numSlots")}, menu{Hash32("UI-MainMenu")};
            if (gIncheonMenu && name.mUID == slots.mUID && set == gFindSet(menu) &&
                value && !strcmp(static_cast<const char*>(value), "7"))
                return const_cast<char*>("8");
            return value;
        }

        void* __fastcall HookGetList(void* set, const eng::qSymbol& name, int depth)
        {
            auto* list = gGetList(set, name, depth);
            static const eng::qSymbol items{Hash32("items")}, menu{Hash32("UI-MainMenu")}, pauseMenu{Hash32("UI-PauseMenu")};
            if ((!gIncheonMenu && !gModManagerPauseMenu) || !list || name.mUID != items.mUID) return list;

            // Pause menu injection (both Incheon mode and standard Hong Kong mode)
            if (set == gFindSet(pauseMenu)) {
                static const eng::qSymbol opKey{Hash32("operation")}, capKey{Hash32("caption")};
                static const eng::qSymbol modMgrItemSym{Hash32("UI-SDMOD-ModManager-Pause")};
                void* modMgrItem = gModManagerPauseMenu ? gFindSet(modMgrItemSym) : nullptr;

                auto* stock = static_cast<int64_t*>(Offset(&At<int64_t>(list, 0x10)));
                const auto count = At<uint32_t>(list, 0x28);
                if (!stock || At<uint32_t>(list, 0x18) != 0x1A || At<uint32_t>(list, 0x1C) != sizeof(int64_t) ||
                    count < 4 || count > 256) return list;

                if (gIncheonMenu && IncheonSessionActive()) {
                    // Korean War native pause menu: keep Resume, Map, Redeploy/Restart, Mod Manager, Options, Quit
                    alignas(16) static uint8_t kwPause[0x30];
                    static std::vector<int64_t> pauseValues;
                    static std::vector<uint32_t> pauseWeights;
                    static const eng::qSymbol kwSetSym{Hash32("UI-SDMOD-Incheon-Pause")};
                    void* itemResume = nullptr;
                    void* itemMap = nullptr;
                    void* itemOptions = nullptr;
                    void* itemQuit = nullptr;
                    for (uint32_t i = 0; i < count; ++i) {
                        auto* item = Offset(&stock[i]);
                        if (!item) continue;
                        const char* op = static_cast<const char*>(gGetString(item, opKey, 1));
                        const char* cap = static_cast<const char*>(gGetString(item, capKey, 1));
                        if (op && !_stricmp(op, "gameresume") && !itemResume) itemResume = item;
                        else if (op && !_stricmp(op, "worldmap") && !itemMap) itemMap = item;
                        else if (op && !_stricmp(op, "main_menu") && !itemQuit) itemQuit = item;
                        else if (!op && cap && strstr(cap, "OPTIONS") && !itemOptions) itemOptions = item;
                    }
                    std::vector<void*> picked;
                    if (itemResume) picked.push_back(itemResume);
                    if (itemMap) picked.push_back(itemMap);
                    if (auto* kwPauseSet = gFindSet(kwSetSym)) {
                        if (auto* kwList = gGetList(kwPauseSet, items, 1)) {
                            auto* kwStock = static_cast<int64_t*>(Offset(&At<int64_t>(kwList, 0x10)));
                            const auto kwCount = At<uint32_t>(kwList, 0x28);
                            if (kwStock && kwCount <= 8) {
                                for (uint32_t i = 0; i < kwCount; ++i) {
                                    auto* item = Offset(&kwStock[i]);
                                    if (!item) continue;
                                    const char* op = static_cast<const char*>(gGetString(item, opKey, 1));
                                    if (IncheonFreeRoam() && op && !_stricmp(op, "sdmod_incheon_restart")) continue;
                                    picked.push_back(item);
                                }
                            }
                        }
                    }
                    if (modMgrItem) picked.push_back(modMgrItem);
                    if (itemOptions) picked.push_back(itemOptions);
                    if (itemQuit) picked.push_back(itemQuit);
                    if (picked.size() >= 3) {
                        memcpy(kwPause, list, sizeof(kwPause));
                        pauseValues.resize(picked.size());
                        for (size_t i = 0; i < picked.size(); ++i)
                            pauseValues[i] = ToOffset(&pauseValues[i], picked[i]);
                        At<int64_t>(kwPause, 0x08) = ToOffset(kwPause + 0x08, Offset(&At<int64_t>(list, 0x08)));
                        At<int64_t>(kwPause, 0x10) = ToOffset(kwPause + 0x10, pauseValues.data());
                        if (Offset(&At<int64_t>(list, 0x20))) {
                            pauseWeights.assign(picked.size(), 1);
                            At<int64_t>(kwPause, 0x20) = ToOffset(kwPause + 0x20, pauseWeights.data());
                            At<uint32_t>(kwPause, 0x2C) = static_cast<uint32_t>(picked.size());
                        }
                        At<uint32_t>(kwPause, 0x28) = static_cast<uint32_t>(picked.size());
                        return kwPause;
                    }
                    return list;
                }

                // Standard Hong Kong pause menu: insert MOD MANAGER right before Options (or Main Menu)
                if (modMgrItem) {
                    alignas(16) static uint8_t hkPause[0x30];
                    static std::vector<int64_t> hkValues;
                    static std::vector<uint32_t> hkWeights;
                    std::vector<void*> picked;
                    picked.reserve(count + 1);
                    bool inserted = false;
                    for (uint32_t i = 0; i < count; ++i) {
                        auto* item = Offset(&stock[i]);
                        if (!item) continue;
                        const char* op = static_cast<const char*>(gGetString(item, opKey, 1));
                        const char* cap = static_cast<const char*>(gGetString(item, capKey, 1));
                        if (!inserted && ((!op && cap && strstr(cap, "OPTIONS")) || (op && !_stricmp(op, "main_menu")))) {
                            picked.push_back(modMgrItem);
                            inserted = true;
                        }
                        picked.push_back(item);
                    }
                    if (!inserted) picked.push_back(modMgrItem);
                    memcpy(hkPause, list, sizeof(hkPause));
                    hkValues.resize(picked.size());
                    for (size_t i = 0; i < picked.size(); ++i)
                        hkValues[i] = ToOffset(&hkValues[i], picked[i]);
                    At<int64_t>(hkPause, 0x08) = ToOffset(hkPause + 0x08, Offset(&At<int64_t>(list, 0x08)));
                    At<int64_t>(hkPause, 0x10) = ToOffset(hkPause + 0x10, hkValues.data());
                    if (Offset(&At<int64_t>(list, 0x20))) {
                        hkWeights.assign(picked.size(), 1);
                        At<int64_t>(hkPause, 0x20) = ToOffset(hkPause + 0x20, hkWeights.data());
                        At<uint32_t>(hkPause, 0x2C) = static_cast<uint32_t>(picked.size());
                    }
                    At<uint32_t>(hkPause, 0x28) = static_cast<uint32_t>(picked.size());
                    return hkPause;
                }
                return list;
            }

            if (!gIncheonMenu || set != gFindSet(menu)) return list;

            // UI menus borrow this read-only list. Keep the stock entries and
            // build new self-relative element offsets with the island entry.
            alignas(16) static uint8_t combined[0x30];
            static std::vector<int64_t> values;
            static std::vector<uint32_t> weights;
            if (!values.empty()) return combined;
            static const eng::qSymbol entry{Hash32("UI-SDMOD-Incheon")}, operation{Hash32("operation")};
            auto* incheon = gFindSet(entry);
            auto* stock = static_cast<int64_t*>(Offset(&At<int64_t>(list, 0x10)));
            const auto count = At<uint32_t>(list, 0x28);
            if (!incheon || !stock || At<uint32_t>(list, 0x18) != 0x1A ||
                At<uint32_t>(list, 0x1C) != sizeof(int64_t) || count < 4 || count > 256) return list;
            uint32_t insertion = count;
            for (uint32_t i = 0; i < count; ++i) {
                auto* item = Offset(&stock[i]);
                const char* op = item ? static_cast<const char*>(gGetString(item, operation, 1)) : nullptr;
                if (op && !_stricmp(op, "flow_cny")) { insertion = i + 1; break; }
            }
            if (insertion == count) return list;
            memcpy(combined, list, sizeof(combined));
            values.resize(count + 1);
            for (uint32_t i = 0; i < count + 1; ++i) {
                auto* item = i == insertion ? incheon : Offset(&stock[i - (i > insertion)]);
                values[i] = ToOffset(&values[i], item);
            }
            At<int64_t>(combined, 0x08) = ToOffset(combined + 0x08, Offset(&At<int64_t>(list, 0x08)));
            At<int64_t>(combined, 0x10) = ToOffset(combined + 0x10, values.data());
            if (auto* original = static_cast<uint32_t*>(Offset(&At<int64_t>(list, 0x20)))) {
                weights.assign(original, original + count);
                weights.insert(weights.begin() + insertion, 1);
                At<int64_t>(combined, 0x20) = ToOffset(combined + 0x20, weights.data());
                ++At<uint32_t>(combined, 0x2C);
            }
            At<uint32_t>(combined, 0x28) = count + 1;
            gIncheonEntryVisible = true;
            Log("incheon: added native menu entry after DLC stories (index %u)", insertion);
            return combined;
        }

        void __fastcall HookSetSaveFlow(void* gsl, const eng::qSymbol& flow)
        {
            gSetSaveFlow(gsl, flow);
            if (IncheonSessionActive()) gAssignString(gsl, "-Incheon");
        }

        void __fastcall HookMenuInit(void* self, void* message)
        {
            if (IncheonSessionActive()) {
                SetIncheonSession(false);
                gIncheonLoading = false;
                Log("incheon: returned cleanly to native Main Menu");
            }
            gMenuInit(self, message);
        }

        bool LaunchIncheon(void* self, bool freeRoam)
        {
            if (At<int>(self, kMenuState) != MM_MAIN || !IsTop(self) || IncheonSessionActive()) return true;
            if (!gGslIsIdle(gGslInstance())) return true;
            if (!CopyFileA("sdmod\\mods\\incheon\\starting-save.dat", "Save\\HK Autosave-Incheon Slot", FALSE)) {
                Log("incheon: could not open separate starting save (%lu)", GetLastError());
                return true;
            }

            gAutoDone = true;
            gOverrideActive = false;
            SetIncheonSession(true, freeRoam);
            At<uint32_t>(self, 0x29C) = Hash32("Main");
            SendUiMessage(self, G<uint32_t>(kMsgMemcardContinue));
            gIncheonLoading = At<int>(self, kMenuState) == MM_WAIT_HEADERS_CONTINUE;
            if (!gIncheonLoading) SetIncheonSession(false);
            if (gIncheonLoading && EnsureMenuRenderer()) SetIncheonArrivalLoading(true, freeRoam);
            Log("incheon: native menu launch %s (%s)", gIncheonLoading ? "accepted" : "refused", freeRoam ? "free roam" : "mission");
            return true;
        }

        bool __fastcall HookMenuMessage(void* self, uint32_t id, void* message)
        {
            if (id == gIncheonMissionId || id == gIncheonFreeRoamId)
                return LaunchIncheon(self, id == gIncheonFreeRoamId);
            return gMenuMessage(self, id, message);
        }

        bool __fastcall HookPauseMessage(void* self, uint32_t id, void* message)
        {
            static bool gConfirmingMainMenu = false;
            static const uint32_t mainMenuId = Hash32("MAIN_MENU");
            static const uint32_t resumeId   = Hash32("GAMERESUME");
            if (gModManagerPauseMenu && id == gModManagerId) {
                OpenModMenu();
                return true;
            }
            if (id == resumeId || id == mainMenuId) {
                CloseModMenu();
            }
            if (IncheonSessionActive()) {
                if (id == mainMenuId) {
                    gConfirmingMainMenu = true;
                } else if (gConfirmingMainMenu && id == 0xB150B396u) {
                    gConfirmingMainMenu = false;
                    SetIncheonSession(false);
                    gIncheonLoading = false;
                    Log("incheon: tearing down session before returning to Main Menu");
                } else if (id == Hash32("GAMERESUME") || id == 0x2E3580D8u /* DIALOG_BOX_NO */) {
                    gConfirmingMainMenu = false;
                }
            } else {
                gConfirmingMainMenu = false;
            }
            if (IncheonSessionActive() && (id == gIncheonRedeployId || id == gIncheonRestartId)) {
                if (id == gIncheonRestartId) RestartIncheonOperation();
                RedeployIncheonPlayer();
                static const uint32_t resumeId = Hash32("GAMERESUME");
                return gPauseMessage(self, resumeId, message);
            }
            return gPauseMessage(self, id, message);
        }

        void __fastcall HookPushScreenPack(void* mgr, const char* screenName, const char* packPath, void* cb, uint32_t flags)
        {
            if (IncheonSessionActive() && screenName && !_stricmp(screenName, "MainMenu")) {
                SetIncheonSession(false);
                gIncheonLoading = false;
                Log("incheon: session cleared on QueueLoadAndPush:MainMenu");
            }
            if (IncheonSessionActive() && screenName && !_stricmp(screenName, "Loading")) {
                packPath = IncheonFreeRoam()
                    ? "Data\\Mods\\Incheon\\Loading\\loading_incheon_roam_tp.perm.bin"
                    : "Data\\Mods\\Incheon\\Loading\\loading_incheon_tp.perm.bin";
                Log("incheon: native UIHKScreenLoading texture pack -> %s", packPath);
            }
            gPushScreenPack(mgr, screenName, packPath, cb, flags);
        }

        void __fastcall HookLoadingInit(void* self, void* message)
        {
            gLoadingInit(self, message);
            if (!IncheonSessionActive() || !gScaleformInvoke) return;
            auto* renderable = At<uint8_t*>(self, 0x60);
            auto* movie = renderable ? At<void*>(renderable, 0x140) : nullptr;
            if (!movie) return;
            static constexpr const char* kMissionTips[] = {
                "OPERATION CHROMITE  //  15 SEPTEMBER 1950 — Advance with UN & ROK squads from cover to cover and secure the Railhead, Port Village, and Observation Hill.",
                "WOLMI-DO LANDING — Flank KPA machine-gun nests through the port village alleys and use sandbags and timber crates for solid cover.",
                "INCHEON SECTOR — Open the Tactical Map from the Pause Menu to track live Allied UN/ROK forces and Communist KPA/PVA positions across Wolmi-do."
            };
            static constexpr const char* kRoamTips[] = {
                "WOLMI-DO SECTOR  //  FREE ROAM PATROL — Explore Green Beach, the Railhead Pier, Wolmi Port Village, and Observation Hill."
            };
            static unsigned tipIndex = 0;
            const char* tip = IncheonFreeRoam() ? kRoamTips[0] : kMissionTips[tipIndex++ % _countof(kMissionTips)];
            GFxValue arg{};
            arg.type = 6; // VT_String
            arg.val.str = tip;
            gScaleformInvoke(movie, "Set_Text", nullptr, &arg, 1);
            RequestIncheonDelayedFrame("sdmod\\incheon-loading-native.bmp", 250);
            Log("incheon: native Scaleform loading tip set");
        }

        void __fastcall HookPauseDisplayInfo(void* self)
        {
            if (!IncheonSessionActive()) {
                gPauseDisplayInfo(self);
                return;
            }
            // In Incheon, suppress Hong Kong HK$/Triad/Cop stats and feed live Korean War theater
            // intel directly into Sleeping Dogs' native Scaleform PauseMenu ticker.
            if (!gScaleformInvoke) return;
            auto* renderable = At<uint8_t*>(self, 0x60);
            auto* movie = renderable ? At<void*>(renderable, 0x140) : nullptr;
            if (!movie) return;
            IncheonTacticalSnapshot snap;
            GetIncheonTacticalSnapshot(snap);
            char header[160], ticker[256];
            if (IncheonFreeRoam()) {
                sprintf_s(header, "WOLMI-DO  |  UN: %d", snap.alliedAlive);
                sprintf_s(ticker, "OPERATION CHROMITE  //  WOLMI-DO FREE ROAM  |  ALLIED UNITS: %d  |  OPEN MAP FOR 1950 AMS TOPOGRAPHIC SECTOR",
                    snap.alliedAlive);
            } else {
                sprintf_s(header, "UN/ROK: %d  |  KPA: %d", snap.alliedAlive, snap.enemyAlive);
                sprintf_s(ticker, "OPERATION CHROMITE  //  INCHEON 1950  |  UN/ROK ALLIED: %d  |  KPA/PVA HOSTILES: %d",
                    snap.alliedAlive, snap.enemyAlive);
            }
            // Replace top-right "HK $5,555,555" natively via PauseMenu_DisplayInfo(label, triadXP, copXP, faceXP)
            GFxValue infoArgs[4]{};
            infoArgs[0].type = 6; // VT_String
            infoArgs[0].val.str = header;
            for (int i = 1; i < 4; ++i) {
                infoArgs[i].type = 5; // VT_Number
                infoArgs[i].val.num = 0.0;
            }
            gScaleformInvoke(movie, "PauseMenu_DisplayInfo", nullptr, infoArgs, 4);
            GFxValue showArg{};
            showArg.type = 2; // VT_Boolean
            showArg.val.b = true;
            gScaleformInvoke(movie, "PauseMenu_ShowTicker", nullptr, &showArg, 1);
            GFxValue textArg{};
            textArg.type = 6; // VT_String
            textArg.val.str = ticker;
            gScaleformInvoke(movie, "PauseMenu_AddTickerInfo", nullptr, &textArg, 1);
        }

        // ---- skip_intro: splash -------------------------------------------------------------
        void __fastcall HookSplashUpdate(void* self, float dt)
        {
            int st = At<int>(self, kSplashState);
            if (st != gLastSplashState) { Log("fastboot: splash state %d", st); gLastSplashState = st; }
            if (IsTop(self)) {
                switch (st) {
                case SPL_INTRO_MOVIE:
                case SPL_MOVIE_DONE:
                    gMovieStop(static_cast<uint8_t*>(self) + kSplashMovie);  // no-op when nothing is open
                    At<int>(self, kSplashState) = SPL_PRESS_START;
                    break;
                case SPL_PRESS_START:
                    // same as the player pressing Start: sets the active controller, state -> 4
                    SendUiMessage(self, G<uint32_t>(kMsgButtonStart));
                    break;
                case SPL_WAIT_AUTOSAVE_NOTICE:
                    // original case 5 minus pushing the "autosave notice" dialog, then what that
                    // dialog's OK (DIALOG_OK_AUTOSAVE, splash state 8) calls: 0x5D7C70.
                    {
                        void* gsl = gGslInstance();
                        if (At<int>(gsl, kGslOperation) == 0 && G<uint32_t>(kSaveBusyCounter) == 0) {
                            G<uint8_t>(kAutosaveFlagA) = 1;
                            gAutosaveNotice();
                            G<uint8_t>(kAutosaveFlagB) = 1;
                            Log("fastboot: autosave notice skipped -> main menu");
                            gSplashFinish(self);  // state 11, stop movie, push MainMenu (or Options_Calibration on first run)
                        }
                    }
                    break;
                default: break;
                }
            }
            gSplashUpdate(self, dt);
        }

        // ---- autoload: main menu ------------------------------------------------------------
        int __fastcall HookMostRecentSlot(void* gsl)
        {
            int r = gMostRecent(gsl);
            if (gOverrideActive && gForceSlot >= 0) {
                int s = gForceSlot;
                uint32_t n = At<uint32_t>(gsl, kGslNumSlots);
                bool inRange = s == kSlotAutosave || static_cast<uint32_t>(s) < n;
                if (inRange && At<int>(gsl, kGslHeaders + s * 0x50) == kHeaderValid) return s;
                static bool warned;
                if (!warned) { warned = true; Log("fastboot: autoload_slot %d has no valid header in this flow; using newest (%d)", s, r); }
            }
            return r;
        }

        void Finish(const char* why)
        {
            gAutoDone = true;
            gOverrideActive = false;
            Log("fastboot: autoload %s", why);
        }

        void __fastcall HookMainMenuUpdate(void* self, float dt)
        {
            gMainMenuUpdate(self, dt);
            int st = At<int>(self, kMenuState);
            if (gIncheonLoading) {
                if (st == MM_OUTRO || st == MM_EXIT) gIncheonLoading = false;
                else if (st == MM_MAIN) {
                    gIncheonLoading = false;
                    SetIncheonSession(false);
                    gSetSaveFlow(gGslInstance(), eng::qSymbol{Hash32("Main")});
                    Log("incheon: starting save load failed");
                }
            }
            if (gIncheonProbe && gIncheonEntryVisible && st == MM_MAIN && At<int>(self, kMenuFlowCheck) >= 3 &&
                IsTop(self) && gGslIsIdle(gGslInstance())) {
                if (++gIncheonProbeFrames == 45 && EnsureMenuRenderer())
                    RequestIncheonSceneFrame("sdmod\\incheon-main-menu.bmp");
                if (gIncheonProbeFrames >= 60) {
                    gIncheonProbe = false;
                    SendUiMessage(self, gIncheonProbeMode == 2 ? gIncheonFreeRoamId : gIncheonMissionId);
                    return;
                }
            }
            if (!gAutoload || gAutoDone) return;
            if (gAutoFired) {
                if (st == MM_OUTRO || st == MM_EXIT) Finish("done: game is loading");
                else if (st == MM_MAIN) Finish("FAILED: main menu went back to STATE_MAIN (load refused or failed)");
                return;
            }
            ++gMenuFrames;
            void* gsl = gGslInstance();
            bool ready = st == MM_MAIN
                && At<int>(self, kMenuFlowCheck) >= 3
                && At<uint8_t>(self, kMenuContinueOn) != 0
                && At<uint32_t>(self, kMenuWidgetSt) <= 1
                && IsTop(self)
                && gGslIsIdle(gsl)
                && gMostRecent(gsl) != -1;
            if (!ready) {
                gStableFrames = 0;
                if (gMenuFrames == 60 * 60) Log("fastboot: autoload still waiting after ~60 s (state %d, flowcheck %d, continue %d)",
                    st, At<int>(self, kMenuFlowCheck), At<uint8_t>(self, kMenuContinueOn));
                return;
            }
            if (++gStableFrames < 30) return;  // ~0.5 s of a settled menu
            gOverrideActive = true;
            uint32_t id = G<uint32_t>(kMsgMemcardContinue);
            SendUiMessage(self, id);
            int now = At<int>(self, kMenuState);
            Log("fastboot: Continue sent (msg %08X), menu state %d -> %d", id, st, now);
            if (now == MM_WAIT_HEADERS_CONTINUE) {
                gAutoFired = true;
            } else {
                gOverrideActive = false;
                gStableFrames = 0;
                if (++gFireAttempts >= 3) Finish("FAILED: menu did not accept Continue");
            }
        }

        // ---- helpers ------------------------------------------------------------------------
        bool ApplyPatch(const Patch& p)
        {
            auto a = reinterpret_cast<uint8_t*>(Base() + p.gog);
            if (memcmp(a, p.orig, p.origLen) != 0) {
                char got[3 * 8 + 1] = {};
                for (int i = 0; i < p.origLen; ++i) wsprintfA(got + i * 3, "%02X ", a[i]);
                Log("fastboot: patch '%s' at %08X: original bytes differ (%s); skipped", p.name, p.gog, got);
                return false;
            }
            DWORD old;
            if (!VirtualProtect(a, p.patchLen, PAGE_EXECUTE_READWRITE, &old)) {
                Log("fastboot: patch '%s': VirtualProtect failed (%lu)", p.name, GetLastError());
                return false;
            }
            memcpy(a, p.patch, p.patchLen);
            VirtualProtect(a, p.patchLen, old, &old);
            FlushInstructionCache(GetCurrentProcess(), a, p.patchLen);
            Log("fastboot: patched '%s' at %08X (Steam %08X)", p.name, p.gog, p.steam);
            return true;
        }

        bool Hook(const Func& f, void* detour, void** orig)
        {
            void* p = Resolve(f);
            if (!p) return false;
            if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
                Log("fastboot: hook FAILED: %s", f.name);
                return false;
            }
            Log("fastboot: hooked %s", f.name);
            return true;
        }

        template <class T> bool Get(const Func& f, T& out)
        {
            out = reinterpret_cast<T>(Resolve(f));
            return out != nullptr;
        }

        bool IsGog()
        {
            // Resolve() only maps GOG addresses here (steam == 0); also check the image identity.
            auto base = Base();
            auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
            auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            return nt->FileHeader.TimeDateStamp == 0x543D6BB0 &&
                   nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress == 0x201D660;
        }

        int ParseSlot(const char* s)
        {
            while (*s == ' ' || *s == '\t') ++s;
            if (!*s || (!_strnicmp(s, "auto", 4) && (s[4] == 0 || s[4] == ' ' || s[4] == ';'))) return -1;
            if (!_strnicmp(s, "autosave", 8)) return kSlotAutosave;
            int n = atoi(s);
            if (n >= 1 && n <= 4) return n - 1;  // "HK GameSlot<postfix> N" == slot N-1
            Log("fastboot: autoload_slot '%s' not understood; using auto", s);
            return -1;
        }
    }

    bool IncheonWorldMapOpen()
    {
        if (!IncheonSessionActive() || !gGetTopScreen) return false;
        void* manager = G<void*>(kUIScreenManagerPtr);
        auto* screen = manager ? static_cast<const uint8_t*>(gGetTopScreen(manager)) : nullptr;
        return screen && (_strnicmp(reinterpret_cast<const char*>(screen) + 0x18, "WorldMap", 9) == 0 ||
            _strnicmp(reinterpret_cast<const char*>(screen) + 0x18, "UIHKScreenWorldMap", 19) == 0);
    }

    bool PauseMenuOpen()
    {
        if (!gGetTopScreen) return false;
        void* manager = G<void*>(kUIScreenManagerPtr);
        auto* screen = manager ? static_cast<const uint8_t*>(gGetTopScreen(manager)) : nullptr;
        return screen && (_strnicmp(reinterpret_cast<const char*>(screen) + 0x18, "PauseMenu", 10) == 0 ||
            _strnicmp(reinterpret_cast<const char*>(screen) + 0x18, "UIHKScreenPauseMenu", 20) == 0);
    }

    bool IncheonPauseMenuOpen()
    {
        return IncheonSessionActive() && PauseMenuOpen();
    }

    void QueueIncheonWorldMapProbe()
    {
        static constexpr Func open{"Pause game and open map", 0, 0x5F3AB0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20"};
        static constexpr Func hide{"Suspend gameplay HUD", 0, 0x5F4430, "48 83 EC 28 48 8B 05 8D C8 E3 01"};
        static const auto pause = reinterpret_cast<bool(__fastcall*)(const char*)>(Resolve(open));
        static const auto hideHud = reinterpret_cast<void(__fastcall*)()>(Resolve(hide));
        if (pause && hideHud && pause("WorldMap")) hideHud();
    }

    void QueueIncheonPauseMenuProbe()
    {
        static constexpr Func open{"Pause game and open menu", 0, 0x5F3AB0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20"};
        static constexpr Func hide{"Suspend gameplay HUD", 0, 0x5F4430, "48 83 EC 28 48 8B 05 8D C8 E3 01"};
        static const auto pause = reinterpret_cast<bool(__fastcall*)(const char*)>(Resolve(open));
        static const auto hideHud = reinterpret_cast<void(__fastcall*)()>(Resolve(hide));
        if (pause && hideHud && pause("PauseMenu")) hideHud();
    }

    void TriggerIncheonPauseQuitProbe(bool confirmDialog)
    {
        if (!gGetTopScreen) return;
        static void* pauseScreen;
        void* manager = G<void*>(kUIScreenManagerPtr);
        void* screen = manager ? gGetTopScreen(manager) : nullptr;
        if (!confirmDialog) {
            if (!screen) return;
            pauseScreen = screen;
            const uint32_t msgId = Hash32("MAIN_MENU");
            SendUiMessage(screen, msgId);
            Log("incheon: pause quit probe sent MAIN_MENU (%08X) to top screen %s",
                msgId, reinterpret_cast<const char*>(screen) + 0x18);
            return;
        }
        if (!pauseScreen) return;
        const uint32_t yesId = G<uint32_t>(0x2431FA8);
        SendUiMessage(pauseScreen, yesId);
        Log("incheon: pause quit probe sent native confirm (%08X) to PauseMenu", yesId);
        pauseScreen = nullptr;
    }

    void InstallFastBoot()
    {
        char ini[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, ini, nullptr);
        gSkipIntro = GetPrivateProfileIntA("boot", "skip_intro", 0, ini) != 0;
        gAutoload = GetPrivateProfileIntA("boot", "autoload", 0, ini) != 0;
        char slot[32] = {};
        GetPrivateProfileStringA("boot", "autoload_slot", "auto", slot, sizeof(slot), ini);
        gForceSlot = ParseSlot(slot);
        const bool installIncheon = IncheonInstalled();
        Log("fastboot: skip_intro=%d autoload=%d autoload_slot=%s (%d)", gSkipIntro, gAutoload, slot, gForceSlot);
        if (!IsGog()) {
            Log("fastboot: only mapped for GOG CL492282; disabled");
            return;
        }

        if (gSkipIntro) {
            for (const auto& p : kPatches) ApplyPatch(p);
            if (Get(kMoviePlayerStop, gMovieStop) && Get(kSplashFinish, gSplashFinish) &&
                Get(kAutosaveNotice, gAutosaveNotice) && Get(kGslInstance, gGslInstance) &&
                Get(kGetTopScreen, gGetTopScreen))
                Hook(kSplashUpdate, reinterpret_cast<void*>(&HookSplashUpdate), reinterpret_cast<void**>(&gSplashUpdate));
            else
                Log("fastboot: splash skip disabled (missing function)");
        }

        bool menuApis = Get(kGslInstance, gGslInstance) &&
            Get(kGslIsIdle, gGslIsIdle) && Get(kGetTopScreen, gGetTopScreen);
        gModManagerId = Hash32("SDMOD_MOD_MANAGER");
        if (menuApis && installIncheon) {
            gIncheonMissionId = Hash32("SDMOD_INCHEON_MISSION");
            gIncheonFreeRoamId = Hash32("SDMOD_INCHEON_FREE_ROAM");
            gIncheonRedeployId = Hash32("SDMOD_INCHEON_REDEPLOY");
            gIncheonRestartId = Hash32("SDMOD_INCHEON_RESTART");
            gIncheonMenu = Get(eng::FindPropertySet, gFindSet) &&
                Hook(kGetString, reinterpret_cast<void*>(&HookGetString), reinterpret_cast<void**>(&gGetString)) &&
                Get(kAssignString, gAssignString) &&
                Hook(kSetSaveFlow, reinterpret_cast<void*>(&HookSetSaveFlow), reinterpret_cast<void**>(&gSetSaveFlow)) &&
                Hook(kMenuInit, reinterpret_cast<void*>(&HookMenuInit), reinterpret_cast<void**>(&gMenuInit)) &&
                Hook(kMenuMessage, reinterpret_cast<void*>(&HookMenuMessage), reinterpret_cast<void**>(&gMenuMessage)) &&
                Hook(kGetList, reinterpret_cast<void*>(&HookGetList), reinterpret_cast<void**>(&gGetList));
            const bool pauseHooked = Hook(kPauseMessage, reinterpret_cast<void*>(&HookPauseMessage), reinterpret_cast<void**>(&gPauseMessage));
            gModManagerPauseMenu = gIncheonMenu && pauseHooked;
            Get(kScaleformInvoke, gScaleformInvoke);
            Hook(kPauseDisplayInfo, reinterpret_cast<void*>(&HookPauseDisplayInfo), reinterpret_cast<void**>(&gPauseDisplayInfo));
            Hook(kPushScreenPack, reinterpret_cast<void*>(&HookPushScreenPack), reinterpret_cast<void**>(&gPushScreenPack));
            Hook(kLoadingInit, reinterpret_cast<void*>(&HookLoadingInit), reinterpret_cast<void**>(&gLoadingInit));
            gIncheonProbeMode = GetPrivateProfileIntA("incheon", "menu_probe", 0, ini);
            gIncheonProbe = gIncheonMenu && gIncheonProbeMode != 0;
            if (!gIncheonMenu) Log("incheon: native menu unavailable");
        } else {
            gModManagerPauseMenu = Get(eng::FindPropertySet, gFindSet) &&
                Get(kGetString, gGetString) &&
                Hook(kGetList, reinterpret_cast<void*>(&HookGetList), reinterpret_cast<void**>(&gGetList)) &&
                Hook(kPauseMessage, reinterpret_cast<void*>(&HookPauseMessage), reinterpret_cast<void**>(&gPauseMessage));
        }
        if (gAutoload) {
            bool ok = menuApis;
            if (ok && gForceSlot >= 0) {
                ok = Hook(kMostRecentSlot, reinterpret_cast<void*>(&HookMostRecentSlot), reinterpret_cast<void**>(&gMostRecent));
            } else if (ok) {
                ok = Get(kMostRecentSlot, gMostRecent);
            }
            gAutoload = ok;
            if (!ok) Log("fastboot: autoload disabled (missing function)");
        }
        if (gAutoload || gIncheonMenu)
            Hook(kMainMenuUpdate, reinterpret_cast<void*>(&HookMainMenuUpdate), reinterpret_cast<void**>(&gMainMenuUpdate));
    }
}
