// Native Scaleform Mod Manager & per-mod Settings UI for Sleeping Dogs: DE (GOG CL492282).
//
// Hijacks Options_DisplayAdvanced ONLY while gModManagerActive is true; when false, all 5 hooks
// tail-call the original trampolines so vanilla Options -> Display -> Advanced is 100% untouched.
//
// All Flash method names, object paths, and GOG CL492282 RVAs are verified directly against
// Options_DisplayAdvanced.gfx (from UI.big) and sdhdship.exe disassembly.
#include "modmenu.hh"
#include "spawnmenu.hh"
#include "engine.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace sdmod
{
    uint32_t Hash32(const char* s); // content.cc (case-sensitive CRC32)

    namespace
    {
        // ---- Verified GOG CL492282 engine RVAs & prologues ----
        constexpr Func kScreenTexMgrInst = {
            "UIScreenTextureManager::Instance", 0, 0x5C1990,
            "48 8B 05 01 E6 E6 01 C3"
        };
        // fastboot.cc may hook 0x5C1AF0 earlier for Incheon loading screens; pass nullptr prologue
        // so Resolve() succeeds and calls cleanly through fastboot's detour.
        constexpr Func kQueueLoadAndPush = {
            "UIScreenTextureManager::QueueLoadAndPush", 0, 0x5C1AF0, nullptr
        };
        constexpr Func kBaseOptionsInit = {
            "UIHKScreenOptions::init", 0, 0x633370,
            "40 53 48 83 EC 20 48 8B D9 E8 12 C9 3F 00"
        };
        constexpr Func kBaseOptionsUpdate = {
            "UIHKScreenOptions::update", 0, 0x63E6B0,
            "40 53 48 83 EC 30 F3 0F 10 81 9C 00 00 00"
        };
        constexpr Func kBaseOptionsHandleMsg = {
            "UIHKScreenOptions::handleMessage", 0, 0x625FD0,
            "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57"
        };
        constexpr Func kBaseOptionsExit = {
            "UIHKScreenOptions::Exit", 0, 0x5D7A30,
            "40 53 48 83 EC 30 48 8B D9 48 8B 0D 90 E4 B9 01"
        };
        constexpr Func kBaseOptionsHelpBar = {
            "UIHKScreenOptions::ShowHelpBar", 0, 0x60EB90,
            "48 8B C4 57 48 81 EC 80 02 00 00 48 C7 44 24 20"
        };
        constexpr Func kGetFlashIntArg = {
            "UIHKScreenOptions::GetFlashIntArg", 0, 0x5E7AF0,
            "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF FF"
        };

        // Hook targets (UIHKScreenOptionsDisplayAdvanced)
        constexpr Func kAdvInit = {
            "UIHKScreenOptionsDisplayAdvanced::init", 0, 0x633DE0,
            "48 8B C4 55 41 56 41 57 48 8D A8 38 FB FF FF"
        };
        constexpr Func kAdvUpdate = {
            "UIHKScreenOptionsDisplayAdvanced::update", 0, 0x63E820,
            "40 53 48 83 EC 30 0F 29 74 24 20 48 8B D9 0F 28"
        };
        constexpr Func kAdvHandleMsg = {
            "UIHKScreenOptionsDisplayAdvanced::handleMessage", 0, 0x6281D0,
            "48 8B C4 57 41 56 41 57 48 83 EC 60 48 C7 40 B8"
        };
        constexpr Func kAdvExit = {
            "UIHKScreenOptionsDisplayAdvanced::Exit", 0, 0x5D7BE0,
            "40 53 48 83 EC 30 48 8B D9 48 8B 0D E0 E2 B9 01"
        };
        constexpr Func kAdvHelpBar = {
            "UIHKScreenOptionsDisplayAdvanced::ShowHelpBar", 0, 0x60F140,
            "48 8B C4 57 48 81 EC 80 02 00 00 48 C7 44 24 20"
        };

        // Scaleform GFx::Movie API
        constexpr Func kGfxInvoke = {
            "Scaleform::GFx::Movie::Invoke", 0, 0x8E6750,
            "48 8B 49 18 4C 8B 11 49 FF A2 C0 01 00 00"
        };
        constexpr Func kGfxSetVar = {
            "Scaleform::GFx::Movie::SetVariable", 0, 0x90EB90,
            "48 8B 49 18 48 8B 01 48 FF A0 80 01 00 00"
        };
        constexpr Func kGfxGetVar = {
            "Scaleform::GFx::Movie::GetVariable", 0, 0x8E0EB0,
            "48 8B 49 18 48 8B 01 48 FF A0 88 01 00 00"
        };

        // Optional native UI sound (UFG::TiDo::PostEvent)
        constexpr Func kAudioPostEvent = {
            "TiDo::PostEvent", 0, 0x143F20,
            "40 57 48 83 EC 40 48 C7 44 24 38 FE FF FF FF"
        };
        constexpr uint32_t kTiDoInstanceRva = 0x2175ED0;
        constexpr uint32_t kSfxMenuOpen     = 0x4A3D1F6Cu;
        constexpr uint32_t kSfxAccept       = kSfxMenuOpen;
        constexpr uint32_t kSfxMenuBack     = 0xA4E5BFBDu;
        constexpr uint32_t kSfxMenuTick     = 0xEDB4A8C7u;

        // UIScreen / UIHKScreenOptions offsets
        constexpr uint32_t kOffRenderable     = 0x60;  // UIScreenRenderable*
        constexpr uint32_t kOffMovie          = 0x140; // Scaleform::GFx::Movie* inside UIScreenRenderable
        constexpr uint32_t kOffOptionsChanged = 0x98;  // bool UIHKScreenOptions::mOptionsChanged

        // Scaleform::GFx::Value (size 0x30, verified against 0x633F00..0x634601)
        struct GFxValue
        {
            void* pPrev = nullptr;
            void* pNext = nullptr;
            void* pObjectInterface = nullptr;
            uint32_t type = 0; // 0=Undef, 1=Null, 2=Bool, 5=Number, 6=String, 0x40=ManagedBit
            uint32_t pad = 0;
            union { const char* str; double num; bool b; void* ptr; } val{};
            uint64_t extra = 0;

            GFxValue() = default;
            ~GFxValue() { Reset(); }
            GFxValue(const GFxValue&) = delete;
            GFxValue& operator=(const GFxValue&) = delete;

            void Reset()
            {
                if ((type & 0x40u) && pObjectInterface) {
                    using Release_t = void(__fastcall*)(void*, GFxValue*, void*);
                    auto vt = *reinterpret_cast<void***>(pObjectInterface);
                    reinterpret_cast<Release_t>(vt[2])(pObjectInterface, this, val.ptr);
                    pObjectInterface = nullptr;
                }
                pPrev = nullptr;
                pNext = nullptr;
                type = 0;
                val.ptr = nullptr;
                extra = 0;
            }

            void SetBool(bool v)         { Reset(); type = 2; val.b = v; }
            void SetNumber(double v)     { Reset(); type = 5; val.num = v; }
            void SetString(const char* s){ Reset(); type = 6; val.str = s ? s : ""; }

            bool IsBool()   const { return (type & 0x0Fu) == 2; }
            bool IsNumber() const { return (type & 0x0Fu) == 5; }
        };
        static_assert(sizeof(GFxValue) == 0x30);

        // ---- Typedefs & resolved function pointers ----
        using Instance_t         = void*(__fastcall*)();
        using QueueLoadAndPush_t = void(__fastcall*)(void*, const char*, void*);
        using Init_t             = void(__fastcall*)(void*, void*);
        using Update_t           = void(__fastcall*)(void*, float);
        using HandleMessage_t    = bool(__fastcall*)(void*, uint32_t, void*);
        using Exit_t             = void(__fastcall*)(void*);
        using ShowHelpBar_t      = void(__fastcall*)(void*);
        using GetFlashIntArg_t   = int(__fastcall*)(void*);
        using GfxInvoke_t        = bool(__fastcall*)(void*, const char*, GFxValue*, const GFxValue*, uint32_t);
        using GfxSetVar_t        = bool(__fastcall*)(void*, const char*, const GFxValue*, int);
        using GfxGetVar_t        = bool(__fastcall*)(void*, GFxValue*, const char*);
        using AudioPostEvent_t   = void(__fastcall*)(void*, uint32_t, void*, void*, void*);

        Instance_t         gScreenTexMgrInst  = nullptr;
        QueueLoadAndPush_t gQueueLoadAndPush  = nullptr;
        Init_t             gBaseOptionsInit   = nullptr;
        Update_t           gBaseOptionsUpdate = nullptr;
        HandleMessage_t    gBaseOptionsHandle = nullptr;
        Exit_t             gBaseOptionsExit   = nullptr;
        ShowHelpBar_t      gBaseOptionsHelp   = nullptr;
        GetFlashIntArg_t   gGetFlashIntArg    = nullptr;
        GfxInvoke_t        gGfxInvoke         = nullptr;
        GfxSetVar_t        gGfxSetVar         = nullptr;
        GfxGetVar_t        gGfxGetVar         = nullptr;
        AudioPostEvent_t   gAudioPostEvent    = nullptr;

        // Original trampolines for UIHKScreenOptionsDisplayAdvanced
        Init_t          gAdvInitOrig   = nullptr;
        Update_t        gAdvUpdateOrig = nullptr;
        HandleMessage_t gAdvHandleOrig = nullptr;
        Exit_t          gAdvExitOrig   = nullptr;
        ShowHelpBar_t   gAdvHelpOrig   = nullptr;

        // ---- Runtime state ----
        enum class HostMode
        {
            None,
            ModManager,
            Spawner,
        };

        bool gHooksReady       = false;
        HostMode gHostMode     = HostMode::None;
        bool gModManagerActive = false;
        ULONGLONG gPushTickMs  = 0;
        void* gActiveScreen    = nullptr;
        int gActiveProviderIdx = -1; // -1 = Page 0 (MOD MANAGER), >= 0 = gProviders[idx]
        int gSavedModListCursor = 0;

        // Native Scaleform F9 Spawner state
        struct SpawnerRowItem
        {
            std::string label;
            std::string description;
            size_t itemIdx = 0;
            bool valid     = false;
        };
        std::vector<SpawnMenuCategory> gSpawnerCategories;
        int gSpawnerCatIdx = 0;
        std::vector<SpawnerRowItem> gSpawnerItems;
        uint32_t gSpawnerCatMsgId = 0;
        std::vector<uint32_t> gSpawnerItemMsgIds;

        std::vector<Mod>                 gMods;
        std::vector<ModSettingsProvider> gProviders;

        struct Page0Entry
        {
            std::string label;
            std::string rightText;
            std::string description;
            std::string thumbnail;
            int providerIdx = -1; // >= 0 if configurable
        };
        std::vector<Page0Entry>     gPage0Entries;
        std::vector<uint32_t>       gPage0MsgIds;

        std::vector<ModSettingItem> gCurrentItems;
        std::vector<uint32_t>       gCurrentMsgIds;
        int gBackRowIndex  = -1;
        int gResetRowIndex = -1;

        // Precomputed message hashes (qStringHashUpper32)
        uint32_t gHashButtonBack       = 0;
        uint32_t gHashButtonAccept     = 0;
        uint32_t gHashButton1          = 0;
        uint32_t gHashMouseLeft        = 0;
        uint32_t gHashOptionHighlight  = 0;
        uint32_t gHashDpadLeft         = 0;
        uint32_t gHashDpadLeftRep      = 0;
        uint32_t gHashThumbLeft        = 0;
        uint32_t gHashDpadRight        = 0;
        uint32_t gHashDpadRightRep     = 0;
        uint32_t gHashThumbRight       = 0;

        uint32_t HashUpper32(const char* s)
        {
            char buf[128];
            size_t i = 0;
            for (; s && s[i] && i + 1 < sizeof(buf); ++i) {
                unsigned char c = static_cast<unsigned char>(s[i]);
                buf[i] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : static_cast<char>(c);
            }
            buf[i] = '\0';
            return Hash32(buf);
        }

        void PlayUiSound(uint32_t sfxId)
        {
            if (!gAudioPostEvent) return;
            void* tido = *reinterpret_cast<void**>(Base() + kTiDoInstanceRva);
            if (tido) gAudioPostEvent(tido, sfxId, nullptr, nullptr, nullptr);
        }

        void* GetMovie(void* screen)
        {
            if (!screen) return nullptr;
            auto* renderable = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(screen) + kOffRenderable);
            if (!renderable) return nullptr;
            return *reinterpret_cast<void**>(renderable + kOffMovie);
        }

        void ClearOptionsChanged(void* screen)
        {
            if (screen) *reinterpret_cast<bool*>(static_cast<uint8_t*>(screen) + kOffOptionsChanged) = false;
        }

        void SetVarBool(void* movie, const char* path, bool v)
        {
            if (!movie || !gGfxSetVar) return;
            GFxValue gv;
            gv.SetBool(v);
            gGfxSetVar(movie, path, &gv, 1 /* SV_Normal */);
        }

        void SetVarNumber(void* movie, const char* path, double v)
        {
            if (!movie || !gGfxSetVar) return;
            GFxValue gv;
            gv.SetNumber(v);
            gGfxSetVar(movie, path, &gv, 1 /* SV_Normal */);
        }

        void SetVarString(void* movie, const char* path, const char* s)
        {
            if (!movie || !gGfxSetVar) return;
            GFxValue gv;
            gv.SetString(s);
            gGfxSetVar(movie, path, &gv, 1 /* SV_Normal */);
        }

        int GetSelectedIndex(void* movie)
        {
            if (!movie || !gGfxInvoke) return 0;
            GFxValue ret;
            if (gGfxInvoke(movie, "OptionList_GetSelectedIndex", &ret, nullptr, 0) && ret.IsNumber()) {
                return static_cast<int>(ret.val.num);
            }
            if (gGfxGetVar) {
                GFxValue gv;
                if (gGfxGetVar(movie, &gv, "gSelectedIndex") && gv.IsNumber()) {
                    return static_cast<int>(gv.val.num);
                }
            }
            return 0;
        }

        int GetSelectedSlot(void* movie)
        {
            if (!movie || !gGfxInvoke) return 0;
            GFxValue ret;
            if (gGfxInvoke(movie, "OptionList_GetSelectedSlot", &ret, nullptr, 0) && ret.IsNumber()) {
                return static_cast<int>(ret.val.num);
            }
            return 0;
        }

        bool HitTestSelectedSlot(void* movie, int slotIdx, int x, int y)
        {
            if (!movie || !gGfxInvoke || slotIdx < 0 || slotIdx >= 9) return false;
            char path[64];
            sprintf_s(path, "mcOptionList.slot%d.mouseHitRegion.hitTest", slotIdx);
            GFxValue args[2];
            args[0].SetNumber(static_cast<double>(x));
            args[1].SetNumber(static_cast<double>(y));
            GFxValue ret;
            return gGfxInvoke(movie, path, &ret, args, 2) && ret.IsBool() && ret.val.b;
        }

        void SetHeaderTitle(void* movie, const char* title)
        {
            SetVarString(movie, "mc_header.tf_header.text", title);
            SetVarString(movie, "mc_headerBack.tf_header.text", title);
        }

        void AddTxt2Row(void* movie, const char* optId, const char* label,
            const char* offLabel, const char* onLabel, bool isOn)
        {
            GFxValue args[5];
            args[0].SetString(optId);
            args[1].SetString(label);
            args[2].SetString(offLabel);
            args[3].SetString(onLabel);
            args[4].SetNumber(isOn ? 2.0 : 1.0);
            gGfxInvoke(movie, "OptionList_AddTxt2Option", nullptr, args, 5);
        }

        void AddSpinnerRow(void* movie, int itemIdx, const char* optId, const char* label,
            const std::vector<std::string>& options, int curIdx)
        {
            GFxValue addArgs[2];
            addArgs[0].SetString(optId);
            addArgs[1].SetString(label);
            gGfxInvoke(movie, "OptionList_AddSpinnerOption", nullptr, addArgs, 2);

            char path[96];
            sprintf_s(path, "OptionList.ItemArr.%d.AddCaption", itemIdx);
            if (options.empty()) {
                GFxValue cap;
                cap.SetString("NONE");
                gGfxInvoke(movie, path, nullptr, &cap, 1);
                curIdx = 0;
            } else {
                for (const auto& opt : options) {
                    GFxValue cap;
                    cap.SetString(opt.c_str());
                    gGfxInvoke(movie, path, nullptr, &cap, 1);
                }
                curIdx = (std::max)(0, (std::min)(static_cast<int>(options.size()) - 1, curIdx));
            }
            sprintf_s(path, "OptionList.ItemArr.%d.value", itemIdx);
            SetVarNumber(movie, path, static_cast<double>(curIdx));
        }

        // Uses slotSpinner (1 caption) instead of slotTxt1 because slotTxt1 in Options_DisplayAdvanced.gfx
        // only embeds a tiny placeholder font glyph subset and clips right-side captions.
        void AddActionSpinnerRow(void* movie, int itemIdx, const char* optId, const char* label,
            const char* rightText)
        {
            GFxValue addArgs[2];
            addArgs[0].SetString(optId);
            addArgs[1].SetString(label);
            gGfxInvoke(movie, "OptionList_AddSpinnerOption", nullptr, addArgs, 2);

            char path[96];
            sprintf_s(path, "OptionList.ItemArr.%d.AddCaption", itemIdx);
            GFxValue cap;
            cap.SetString((rightText && rightText[0]) ? rightText : "OPEN");
            gGfxInvoke(movie, path, nullptr, &cap, 1);

            sprintf_s(path, "OptionList.ItemArr.%d.value", itemIdx);
            SetVarNumber(movie, path, 0.0);
        }

        void SyncHoverDescription(void* movie)
        {
            if (!movie || !gGfxSetVar) return;
            const int selIdx  = GetSelectedIndex(movie);
            const int selSlot = GetSelectedSlot(movie);

            // Hide all slot info callouts first so stale descriptions never linger
            for (int s = 0; s < 9; ++s) {
                char visPath[48];
                sprintf_s(visPath, "mcOptionList.slot%d.mc_info._visible", s);
                SetVarBool(movie, visPath, false);
            }
            const bool modIndex = gHostMode == HostMode::ModManager && gActiveProviderIdx < 0;
            const int previewIdx = selIdx >= 0 ? selIdx : 0;
            SetModMenuThumbnail(modIndex && previewIdx < static_cast<int>(gPage0Entries.size())
                ? gPage0Entries[previewIdx].thumbnail : std::string{});
            if (selSlot < 0 || selSlot >= 9) return;

            std::string desc;
            if (gHostMode == HostMode::Spawner) {
                if (selIdx == 0) {
                    desc = "Use Left / Right to switch spawn category.";
                } else if (selIdx >= 1 && selIdx - 1 < static_cast<int>(gSpawnerItems.size())) {
                    desc = gSpawnerItems[selIdx - 1].description;
                }
            } else if (gActiveProviderIdx < 0) {
                if (selIdx >= 0 && selIdx < static_cast<int>(gPage0Entries.size())) {
                    desc = gPage0Entries[selIdx].description;
                }
            } else {
                if (selIdx >= 0 && selIdx < static_cast<int>(gCurrentItems.size())) {
                    desc = gCurrentItems[selIdx].description;
                }
            }
            if (desc.empty()) return;

            char path[64];
            sprintf_s(path, "mcOptionList.slot%d.mc_info._visible", selSlot);
            SetVarBool(movie, path, true);
            sprintf_s(path, "mcOptionList.slot%d.mc_info.textBox.autoSize", selSlot);
            SetVarString(movie, path, "left");
            sprintf_s(path, "mcOptionList.slot%d.mc_info.textBox.verticalAlign", selSlot);
            SetVarString(movie, path, "center");
            sprintf_s(path, "mcOptionList.slot%d.mc_info.textBox.text", selSlot);
            SetVarString(movie, path, desc.c_str());
        }

        std::string BuildInstalledModDescription(const Mod& m)
        {
            std::string parts;
            auto appendPart = [&](size_t count, const char* singular, const char* plural) {
                if (!count) return;
                if (!parts.empty()) parts += ", ";
                char buf[48];
                sprintf_s(buf, "%zu %s", count, count == 1 ? singular : plural);
                parts += buf;
            };
            appendPart(m.archives.size(), "archive", "archives");
            appendPart(m.propertysets.size(), "XML", "XMLs");
            appendPart(m.weapons.size(), "weapon", "weapons");
            appendPart(m.items.size(), "item", "items");

            if (parts.empty()) {
                return "Installed mod (" + m.id + ") — active.";
            }
            return "Installed mod (" + m.id + ") — " + parts + ".";
        }

        const Mod* FindInstalledMod(const std::string& modId)
        {
            for (const auto& m : gMods) {
                if (m.id == modId) return &m;
            }
            return nullptr;
        }

        bool HasProviderForMod(const std::string& modId)
        {
            for (const auto& p : gProviders) {
                if (p.modId == modId) return true;
            }
            return false;
        }

        std::string ModThumbnail(const Mod* mod, const std::string& id)
        {
            if (mod) {
                for (const char* name : {"thumbnail.jpg", "thumbnail.png"}) {
                    const auto path = mod->dir + "\\" + name;
                    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) return path;
                }
            }
            const auto path = "sdmod\\catalog\\" + id + ".jpg";
            return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES ? path : std::string{};
        }

        void PopulateModListPage(void* movie, int cursorIndex = 0)
        {
            if (!movie || !gGfxInvoke) return;
            gActiveProviderIdx = -1;
            gCurrentItems.clear();
            gCurrentMsgIds.clear();
            gBackRowIndex  = -1;
            gResetRowIndex = -1;

            gPage0Entries.clear();
            gPage0MsgIds.clear();

            // 1. Registered configurable mods first
            for (int i = 0; i < static_cast<int>(gProviders.size()); ++i) {
                const auto& p = gProviders[i];
                const Mod* m = FindInstalledMod(p.modId);
                Page0Entry e;
                if (m && !m->name.empty()) e.label = m->name;
                else if (!p.displayName.empty()) e.label = p.displayName;
                else e.label = p.modId;

                if (p.isEnabled) {
                    e.rightText = p.isEnabled() ? "OPEN [ON]" : "OPEN [OFF]";
                } else {
                    e.rightText = "OPEN";
                }
                e.description = !p.summary.empty()
                    ? p.summary
                    : "Press Enter or click to configure settings for this mod.";
                e.thumbnail = ModThumbnail(m, p.modId);
                e.providerIdx = i;
                gPage0Entries.push_back(std::move(e));
            }

            // 2. Remaining installed mods (read-only status rows)
            for (const auto& m : gMods) {
                if (HasProviderForMod(m.id)) continue;
                Page0Entry e;
                e.label       = !m.name.empty() ? m.name : m.id;
                e.rightText   = "ACTIVE";
                e.description = m.description.empty() ? BuildInstalledModDescription(m) : m.description;
                e.thumbnail   = ModThumbnail(&m, m.id);
                e.providerIdx = -1;
                gPage0Entries.push_back(std::move(e));
            }

            // Fallback row if no mods exist
            if (gPage0Entries.empty()) {
                Page0Entry e;
                e.label       = "No Mods Installed";
                e.rightText   = "NONE";
                e.description = "Place mods under sdmod\\mods\\ to manage them here.";
                e.providerIdx = -1;
                gPage0Entries.push_back(std::move(e));
            }

            gGfxInvoke(movie, "OptionList_Clear", nullptr, nullptr, 0);
            SetHeaderTitle(movie, "MOD MANAGER");

            for (size_t i = 0; i < gPage0Entries.size(); ++i) {
                char optId[32];
                sprintf_s(optId, "SDMOD_MOD_%zu", i);
                gPage0MsgIds.push_back(HashUpper32(optId));
                AddActionSpinnerRow(movie, static_cast<int>(i), optId,
                    gPage0Entries[i].label.c_str(), gPage0Entries[i].rightText.c_str());
            }

            gGfxInvoke(movie, "OptionList_Refresh", nullptr, nullptr, 0);
            gGfxInvoke(movie, "ScrollBar_Init", nullptr, nullptr, 0);

            if (cursorIndex >= 0 && cursorIndex < static_cast<int>(gPage0Entries.size())) {
                GFxValue idxVal;
                idxVal.SetNumber(static_cast<double>(cursorIndex));
                gGfxInvoke(movie, "OptionList.SetSelectedIndex", nullptr, &idxVal, 1);
                gGfxInvoke(movie, "ScrollBar_Init", nullptr, nullptr, 0);
            }

            SyncHoverDescription(movie);
            ClearOptionsChanged(gActiveScreen);
        }

        void PopulateSettingsPage(void* movie, int providerIdx, int cursorIndex = 0)
        {
            if (!movie || !gGfxInvoke) return;
            if (providerIdx < 0 || providerIdx >= static_cast<int>(gProviders.size())) {
                PopulateModListPage(movie, gSavedModListCursor);
                return;
            }

            gActiveProviderIdx = providerIdx;
            const auto& prov = gProviders[providerIdx];

            gCurrentItems.clear();
            gCurrentMsgIds.clear();
            gBackRowIndex  = -1;
            gResetRowIndex = -1;

            if (prov.buildItems) {
                prov.buildItems(gCurrentItems);
            }

            if (prov.onResetDefaults) {
                ModSettingItem resetItem;
                resetItem.label       = "Reset Defaults";
                resetItem.description = "Restore all settings for this mod to their default values.";
                resetItem.kind        = ModSettingKind::Action;
                resetItem.actionText  = "RESET";
                resetItem.onActivate  = prov.onResetDefaults;
                gResetRowIndex = static_cast<int>(gCurrentItems.size());
                gCurrentItems.push_back(std::move(resetItem));
            }

            {
                ModSettingItem backItem;
                backItem.label       = "Back to Mod Manager";
                backItem.description = "Return to the Mod Manager list.";
                backItem.kind        = ModSettingKind::Action;
                backItem.actionText  = "BACK";
                gBackRowIndex = static_cast<int>(gCurrentItems.size());
                gCurrentItems.push_back(std::move(backItem));
            }

            gGfxInvoke(movie, "OptionList_Clear", nullptr, nullptr, 0);
            const char* title = !prov.pageTitle.empty()
                ? prov.pageTitle.c_str()
                : (!prov.displayName.empty() ? prov.displayName.c_str() : "MOD SETTINGS");
            SetHeaderTitle(movie, title);

            for (size_t i = 0; i < gCurrentItems.size(); ++i) {
                const auto& item = gCurrentItems[i];
                char optId[32];
                sprintf_s(optId, "SDMOD_OPT_%zu", i);
                gCurrentMsgIds.push_back(HashUpper32(optId));

                if (item.kind == ModSettingKind::Toggle) {
                    const bool cur = item.getBool ? item.getBool() : false;
                    AddTxt2Row(movie, optId, item.label.c_str(),
                        item.offLabel.c_str(), item.onLabel.c_str(), cur);
                } else if (item.kind == ModSettingKind::Spinner) {
                    const int cur = item.getIndex ? item.getIndex() : 0;
                    AddSpinnerRow(movie, static_cast<int>(i), optId, item.label.c_str(), item.options, cur);
                } else {
                    const char* actionCap = !item.actionText.empty() ? item.actionText.c_str() : "SELECT";
                    AddActionSpinnerRow(movie, static_cast<int>(i), optId, item.label.c_str(), actionCap);
                }
            }

            gGfxInvoke(movie, "OptionList_Refresh", nullptr, nullptr, 0);
            gGfxInvoke(movie, "ScrollBar_Init", nullptr, nullptr, 0);

            if (cursorIndex > 0 && cursorIndex < static_cast<int>(gCurrentItems.size())) {
                GFxValue idxVal;
                idxVal.SetNumber(static_cast<double>(cursorIndex));
                gGfxInvoke(movie, "OptionList.SetSelectedIndex", nullptr, &idxVal, 1);
                gGfxInvoke(movie, "ScrollBar_Init", nullptr, nullptr, 0);
            }

            SyncHoverDescription(movie);
            ClearOptionsChanged(gActiveScreen);
        }

        void PopulateSpawnerPage(void* movie, int catIdx, int cursorIndex = 0)
        {
            if (!movie || !gGfxInvoke) return;

            gSpawnerItems.clear();
            gSpawnerItemMsgIds.clear();

            const int catCount = static_cast<int>(gSpawnerCategories.size());
            if (catCount > 0) {
                catIdx = (std::max)(0, (std::min)(catCount - 1, catIdx));
            } else {
                catIdx = 0;
            }
            gSpawnerCatIdx = catIdx;

            std::vector<std::string> catNames;
            catNames.reserve(gSpawnerCategories.size());
            for (const auto& c : gSpawnerCategories) {
                catNames.emplace_back((c.name && c.name[0]) ? c.name : "Category");
            }

            if (catCount > 0) {
                const auto& cat = gSpawnerCategories[catIdx];
                const std::string catName = (cat.name && cat.name[0]) ? cat.name : "Category";
                if (cat.label) {
                    for (size_t i = 0; i < 512; ++i) {
                        const char* lbl = cat.label(i);
                        if (!lbl) break;
                        SpawnerRowItem item;
                        item.label       = lbl;
                        item.description = "Spawn " + item.label + " from " + catName +
                            ". Press Enter or click to spawn.";
                        item.itemIdx     = i;
                        item.valid       = true;
                        gSpawnerItems.push_back(std::move(item));
                    }
                }
            }

            if (gSpawnerItems.empty()) {
                SpawnerRowItem emptyItem;
                emptyItem.label       = "No entries";
                emptyItem.description = "No spawnable entries available in this category.";
                emptyItem.itemIdx     = 0;
                emptyItem.valid       = false;
                gSpawnerItems.push_back(std::move(emptyItem));
            }

            gGfxInvoke(movie, "OptionList_Clear", nullptr, nullptr, 0);
            SetHeaderTitle(movie, "SPAWNER");

            // Row 0: Category spinner (SDMOD_SPN_CAT)
            gSpawnerCatMsgId = HashUpper32("SDMOD_SPN_CAT");
            AddSpinnerRow(movie, 0, "SDMOD_SPN_CAT", "Category", catNames, gSpawnerCatIdx);

            // Rows 1..N: Spawn items via 1-caption slotSpinner (SDMOD_SPN_ITEM_<i>)
            for (size_t i = 0; i < gSpawnerItems.size(); ++i) {
                char optId[32];
                sprintf_s(optId, "SDMOD_SPN_ITEM_%zu", i);
                gSpawnerItemMsgIds.push_back(HashUpper32(optId));
                AddActionSpinnerRow(movie, static_cast<int>(i + 1), optId,
                    gSpawnerItems[i].label.c_str(),
                    gSpawnerItems[i].valid ? "SPAWN" : "NONE");
            }

            gGfxInvoke(movie, "OptionList_Refresh", nullptr, nullptr, 0);
            gGfxInvoke(movie, "ScrollBar_Init", nullptr, nullptr, 0);

            const int totalRows = 1 + static_cast<int>(gSpawnerItems.size());
            if (cursorIndex > 0 && cursorIndex < totalRows) {
                GFxValue idxVal;
                idxVal.SetNumber(static_cast<double>(cursorIndex));
                gGfxInvoke(movie, "OptionList.SetSelectedIndex", nullptr, &idxVal, 1);
                gGfxInvoke(movie, "ScrollBar_Init", nullptr, nullptr, 0);
            }

            SyncHoverDescription(movie);
            ClearOptionsChanged(gActiveScreen);
        }

        bool IsSelectedRowAction(void* movie)
        {
            if (gHostMode == HostMode::Spawner) {
                // Row 0 is the Category spinner; Rows 1..N are 1-caption action spinner rows
                return GetSelectedIndex(movie) > 0;
            }
            if (gActiveProviderIdx < 0) return true; // All Page 0 rows are 1-caption action spinner rows
            const int idx = GetSelectedIndex(movie);
            if (idx < 0 || idx >= static_cast<int>(gCurrentItems.size())) return false;
            return gCurrentItems[idx].kind == ModSettingKind::Action;
        }

        bool ActivateCurrentSelection(void* movie, bool fromAcceptKey)
        {
            const int idx = GetSelectedIndex(movie);
            if (gHostMode == HostMode::Spawner) {
                if (idx == 0) {
                    if (fromAcceptKey && !gSpawnerCategories.empty()) {
                        const int count = static_cast<int>(gSpawnerCategories.size());
                        const int next  = (gSpawnerCatIdx + 1) % count;
                        PlayUiSound(kSfxMenuTick);
                        PopulateSpawnerPage(movie, next, 0);
                        return true;
                    }
                    return false;
                }
                const size_t rowIdx = static_cast<size_t>(idx - 1);
                if (rowIdx < gSpawnerItems.size() && gSpawnerItems[rowIdx].valid &&
                    gSpawnerCatIdx >= 0 && gSpawnerCatIdx < static_cast<int>(gSpawnerCategories.size())) {
                    const auto& cat  = gSpawnerCategories[gSpawnerCatIdx];
                    const auto& item = gSpawnerItems[rowIdx];
                    Log("spawner: selected %s / %s", cat.name ? cat.name : "?", item.label.c_str());
                    PlayUiSound(kSfxAccept);
                    if (cat.spawn) cat.spawn(item.itemIdx);
                }
                return true;
            }

            if (gActiveProviderIdx < 0) {
                if (idx >= 0 && idx < static_cast<int>(gPage0Entries.size())) {
                    const auto& e = gPage0Entries[idx];
                    if (e.providerIdx >= 0) {
                        gSavedModListCursor = idx;
                        PlayUiSound(kSfxMenuOpen);
                        PopulateSettingsPage(movie, e.providerIdx, 0);
                    }
                }
                return true;
            }

            if (idx < 0 || idx >= static_cast<int>(gCurrentItems.size())) return false;
            auto& item = gCurrentItems[idx];

            if (idx == gBackRowIndex) {
                PlayUiSound(kSfxMenuBack);
                PopulateModListPage(movie, gSavedModListCursor);
                return true;
            }

            if (item.kind == ModSettingKind::Action) {
                PlayUiSound(kSfxMenuOpen);
                if (item.onActivate) item.onActivate();
                if (gModManagerActive) {
                    PopulateSettingsPage(movie, gActiveProviderIdx, idx);
                }
                return true;
            }

            // Allow Enter / Gamepad A to toggle Toggle items or advance Spinner items
            if (fromAcceptKey) {
                if (item.kind == ModSettingKind::Toggle && item.getBool && item.setBool) {
                    const bool next = !item.getBool();
                    item.setBool(next);
                    PlayUiSound(kSfxMenuTick);
                    char path[64];
                    sprintf_s(path, "OptionList.ItemArr.%d.value", idx);
                    SetVarNumber(movie, path, next ? 2.0 : 1.0);
                    gGfxInvoke(movie, "OptionList_Refresh", nullptr, nullptr, 0);
                    SyncHoverDescription(movie);
                    ClearOptionsChanged(gActiveScreen);
                    return true;
                }
                if (item.kind == ModSettingKind::Spinner && item.getIndex && item.setIndex && !item.options.empty()) {
                    const int count = static_cast<int>(item.options.size());
                    const int next  = (item.getIndex() + 1) % count;
                    item.setIndex(next);
                    PlayUiSound(kSfxMenuTick);
                    char path[64];
                    sprintf_s(path, "OptionList.ItemArr.%d.value", idx);
                    SetVarNumber(movie, path, static_cast<double>(next));
                    gGfxInvoke(movie, "OptionList_Refresh", nullptr, nullptr, 0);
                    SyncHoverDescription(movie);
                    ClearOptionsChanged(gActiveScreen);
                    return true;
                }
            }
            return false;
        }

        // ---- 5 MinHook Detours on UIHKScreenOptionsDisplayAdvanced ----
        void __fastcall HookAdvInit(void* self, void* data)
        {
            if (!gModManagerActive) {
                gAdvInitOrig(self, data);
                return;
            }

            // Run base UIHKScreenOptions::init (creates Flash movie, sets mState=1, calls ShowHelpBar)
            gBaseOptionsInit(self, data);
            gActiveScreen = self;
            ClearOptionsChanged(self);

            if (void* movie = GetMovie(self)) {
                SetVarBool(movie, "mc_cchar._visible", false);
                if (gHostMode == HostMode::Spawner) {
                    PopulateSpawnerPage(movie, gSpawnerCatIdx, 0);
                } else {
                    PopulateModListPage(movie, gSavedModListCursor);
                }
                PlayUiSound(kSfxMenuOpen);
            }
            if (gHostMode == HostMode::Spawner) {
                Log("modmenu: native Scaleform Spawner initialized (%zu categories)",
                    gSpawnerCategories.size());
            } else {
                Log("modmenu: native Scaleform screen initialized (%zu providers, %zu mods)",
                    gProviders.size(), gMods.size());
            }
        }

        void __fastcall HookAdvUpdate(void* self, float dt)
        {
            if (!gModManagerActive) {
                gAdvUpdateOrig(self, dt);
                return;
            }
            gBaseOptionsUpdate(self, dt);
        }

        bool __fastcall HookAdvHandleMsg(void* self, uint32_t msgId, void* msg)
        {
            if (!gModManagerActive) {
                return gAdvHandleOrig(self, msgId, msg);
            }

            void* movie = GetMovie(self);

            // 1. Back button (Esc / Backspace / Gamepad B / HelpBar Back)
            if (msgId == gHashButtonBack) {
                ClearOptionsChanged(self);
                if (gHostMode == HostMode::ModManager && gActiveProviderIdx >= 0) {
                    PlayUiSound(kSfxMenuBack);
                    PopulateModListPage(movie, gSavedModListCursor);
                    return true;
                }
                gHostMode          = HostMode::None;
                gModManagerActive  = false;
                SetModMenuThumbnail({});
                gActiveScreen      = nullptr;
                gActiveProviderIdx = -1;
                gBaseOptionsExit(self);
                return true;
            }

            // 2. Accept button (Enter / Gamepad A)
            if (msgId == gHashButtonAccept && movie) {
                if (ActivateCurrentSelection(movie, true)) {
                    if (gModManagerActive) {
                        SyncHoverDescription(movie);
                        ClearOptionsChanged(self);
                    }
                    return true;
                }
            }

            // 3. Button1 shortcut for Reset Defaults on a settings subpage
            if (msgId == gHashButton1 && gHostMode == HostMode::ModManager && gActiveProviderIdx >= 0 && movie) {
                const auto& prov = gProviders[gActiveProviderIdx];
                if (prov.onResetDefaults) {
                    const int cur = GetSelectedIndex(movie);
                    PlayUiSound(kSfxMenuOpen);
                    prov.onResetDefaults();
                    PopulateSettingsPage(movie, gActiveProviderIdx, cur);
                    return true;
                }
            }

            // 4. Mouse left click: for 1-caption action spinner rows (Page 0 entries or Subpage Actions),
            //    verify hitTest on the slot's mouseHitRegion so clicks on the HelpBar Back button never
            //    trigger the highlighted row, and return true so Flash cannot fire a duplicate spinner FSCommand.
            if (msgId == gHashMouseLeft && msg && movie) {
                const int mx = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(msg) + 0x38);
                const int my = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(msg) + 0x3C);
                // Sync hover slot to click coordinates first in case cursor jumped
                GFxValue mvArgs[2];
                mvArgs[0].SetNumber(static_cast<double>(mx));
                mvArgs[1].SetNumber(static_cast<double>(my));
                gGfxInvoke(movie, "HandleMouseMove", nullptr, mvArgs, 2);

                if (IsSelectedRowAction(movie)) {
                    const int selSlot = GetSelectedSlot(movie);
                    if (HitTestSelectedSlot(movie, selSlot, mx, my)) {
                        ActivateCurrentSelection(movie, false);
                        if (gModManagerActive) {
                            SyncHoverDescription(movie);
                            ClearOptionsChanged(self);
                        }
                        return true;
                    }
                    // Clicked outside the action row (e.g. HelpBar); let base handle GlobalOverlay HelpBar
                }
            }

            // 5. Ignore Left/Right on 1-caption action spinner rows so pressing Left/Right never
            //    cycles or triggers Page 0 rows or subpage Actions (Reset Defaults / Back / Launch).
            if (movie && IsSelectedRowAction(movie) &&
                (msgId == gHashDpadLeft || msgId == gHashDpadLeftRep || msgId == gHashThumbLeft ||
                 msgId == gHashDpadRight || msgId == gHashDpadRightRep || msgId == gHashThumbRight)) {
                SyncHoverDescription(movie);
                return true;
            }

            // 6. Option highlighted FSCommand
            if (msgId == gHashOptionHighlight) {
                SyncHoverDescription(movie);
                ClearOptionsChanged(self);
                return true;
            }

            // 7. Spawner FSCommands (Category spinner + 1-caption spawn item rows)
            if (gHostMode == HostMode::Spawner) {
                if (msgId == gSpawnerCatMsgId) {
                    int val = gGetFlashIntArg ? gGetFlashIntArg(msg) : 0;
                    if (!gSpawnerCategories.empty()) {
                        val = (std::max)(0, (std::min)(static_cast<int>(gSpawnerCategories.size()) - 1, val));
                    } else {
                        val = 0;
                    }
                    if (movie) {
                        if (val != gSpawnerCatIdx) {
                            PopulateSpawnerPage(movie, val, 0);
                        } else {
                            SyncHoverDescription(movie);
                        }
                    }
                    ClearOptionsChanged(self);
                    return true;
                }
                for (size_t i = 0; i < gSpawnerItemMsgIds.size(); ++i) {
                    if (msgId == gSpawnerItemMsgIds[i]) {
                        if (movie) {
                            char path[64];
                            sprintf_s(path, "OptionList.ItemArr.%zu.value", i + 1);
                            SetVarNumber(movie, path, 0.0);
                            SyncHoverDescription(movie);
                        }
                        ClearOptionsChanged(self);
                        return true;
                    }
                }
            } else if (gActiveProviderIdx < 0) {
                // 8a. Page 0 1-caption spinner FSCommands (ignored; handled cleanly once via Accept + hit-tested
                //     MouseLeft above so Left/Right or duplicate click events never double-fire).
                for (size_t i = 0; i < gPage0MsgIds.size(); ++i) {
                    if (msgId == gPage0MsgIds[i]) {
                        if (movie) {
                            char path[64];
                            sprintf_s(path, "OptionList.ItemArr.%zu.value", i);
                            SetVarNumber(movie, path, 0.0);
                            SyncHoverDescription(movie);
                        }
                        ClearOptionsChanged(self);
                        return true;
                    }
                }
            } else {
                // 8b. Subpage SDMOD_OPT_<i> FSCommands (Toggle / Spinner live callbacks; Action rows ignored)
                for (size_t i = 0; i < gCurrentMsgIds.size(); ++i) {
                    if (msgId != gCurrentMsgIds[i]) continue;
                    const auto& item = gCurrentItems[i];
                    if (item.kind == ModSettingKind::Toggle) {
                        const int val = gGetFlashIntArg ? gGetFlashIntArg(msg) : 1;
                        if (item.setBool) item.setBool(val == 2);
                    } else if (item.kind == ModSettingKind::Spinner) {
                        int val = gGetFlashIntArg ? gGetFlashIntArg(msg) : 0;
                        if (!item.options.empty()) {
                            val = (std::max)(0, (std::min)(static_cast<int>(item.options.size()) - 1, val));
                        }
                        if (item.setIndex) item.setIndex(val);
                    } else if (movie) {
                        // Ignore no-op 1-caption spinner wrap FSCommands on Action rows; keep value clamped to 0
                        char path[64];
                        sprintf_s(path, "OptionList.ItemArr.%zu.value", i);
                        SetVarNumber(movie, path, 0.0);
                    }
                    if (movie) SyncHoverDescription(movie);
                    ClearOptionsChanged(self);
                    return true;
                }
            }

            // 9. Delegate navigation (Up/Down/Left/Right/MouseMove/MouseClick/ScrollWheel/HelpBar) to base
            const bool handled = gBaseOptionsHandle(self, msgId, msg);
            if (gModManagerActive) {
                ClearOptionsChanged(self);
                SyncHoverDescription(GetMovie(self));
            }
            return handled;
        }

        void __fastcall HookAdvExit(void* self)
        {
            if (!gModManagerActive) {
                gAdvExitOrig(self);
                return;
            }
            gHostMode          = HostMode::None;
            gModManagerActive  = false;
            SetModMenuThumbnail({});
            gActiveScreen      = nullptr;
            gActiveProviderIdx = -1;
            ClearOptionsChanged(self);
            gBaseOptionsExit(self);
        }

        void __fastcall HookAdvHelpBar(void* self)
        {
            if (!gModManagerActive) {
                gAdvHelpOrig(self);
                return;
            }
            // Base UIHKScreenOptions::ShowHelpBar shows only [ESC] BACK (no Benchmark/Save buttons)
            gBaseOptionsHelp(self);
        }

        template <class T>
        bool ResolveFn(const Func& f, T& out)
        {
            out = reinterpret_cast<T>(Resolve(f));
            return out != nullptr;
        }

        bool HookFn(const Func& f, void* detour, void** orig)
        {
            void* p = Resolve(f);
            if (!p) {
                Log("modmenu: resolve FAILED: %s", f.name);
                return false;
            }
            if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
                Log("modmenu: hook FAILED: %s", f.name);
                return false;
            }
            return true;
        }
    } // anonymous namespace

    const char* EnsureModManagerPauseXml()
    {
        static constexpr const char* kXmlRelPath = "sdmod\\cache\\modmanager_pause.xml";
        CreateDirectoryA("sdmod", nullptr);
        CreateDirectoryA("sdmod\\cache", nullptr);

        std::ofstream out(kXmlRelPath, std::ios::binary | std::ios::trunc);
        if (out) {
            out << "<PropertySet name=\"UI-SDMOD-ModManager-Pause\">\n"
                << "    <Property name=\"operation\" type=\"String\">sdmod_mod_manager</Property>\n"
                << "    <Property name=\"caption\" type=\"String\">MOD MANAGER</Property>\n"
                << "</PropertySet>\n";
        } else {
            Log("modmenu: FAILED to write %s", kXmlRelPath);
        }
        return kXmlRelPath;
    }

    void RegisterModSettingsProvider(ModSettingsProvider provider)
    {
        for (auto& existing : gProviders) {
            if (existing.modId == provider.modId) {
                existing = std::move(provider);
                Log("modmenu: updated settings provider '%s'", existing.modId.c_str());
                return;
            }
        }
        Log("modmenu: registered settings provider '%s'", provider.modId.c_str());
        gProviders.push_back(std::move(provider));
    }

    void InstallModMenu(const std::vector<Mod>& mods)
    {
        gMods = mods;

        gHashButtonBack      = HashUpper32("BUTTON_BACK_PRESSED");
        gHashButtonAccept    = HashUpper32("BUTTON_ACCEPT_PRESSED");
        gHashButton1         = HashUpper32("BUTTON_BUTTON1_PRESSED");
        gHashMouseLeft       = HashUpper32("MOUSE_BUTTON_LEFT_PRESSED");
        gHashOptionHighlight = HashUpper32("OPTION_HIGHLIGHTED");
        gHashDpadLeft        = HashUpper32("DPAD_LEFT_PRESSED");
        gHashDpadLeftRep     = HashUpper32("DPAD_LEFT_REPEAT");
        gHashThumbLeft       = HashUpper32("THUMBSTICK_LEFT_LEFT");
        gHashDpadRight       = HashUpper32("DPAD_RIGHT_PRESSED");
        gHashDpadRightRep    = HashUpper32("DPAD_RIGHT_REPEAT");
        gHashThumbRight      = HashUpper32("THUMBSTICK_LEFT_RIGHT");

        if (DetectBuild() != Build::GogCL492282) {
            Log("modmenu: only mapped for GOG CL492282; disabled");
            return;
        }

        const bool okApis =
            ResolveFn(kScreenTexMgrInst, gScreenTexMgrInst) &&
            ResolveFn(kQueueLoadAndPush, gQueueLoadAndPush) &&
            ResolveFn(kBaseOptionsInit, gBaseOptionsInit) &&
            ResolveFn(kBaseOptionsUpdate, gBaseOptionsUpdate) &&
            ResolveFn(kBaseOptionsHandleMsg, gBaseOptionsHandle) &&
            ResolveFn(kBaseOptionsExit, gBaseOptionsExit) &&
            ResolveFn(kBaseOptionsHelpBar, gBaseOptionsHelp) &&
            ResolveFn(kGetFlashIntArg, gGetFlashIntArg) &&
            ResolveFn(kGfxInvoke, gGfxInvoke) &&
            ResolveFn(kGfxSetVar, gGfxSetVar) &&
            ResolveFn(kGfxGetVar, gGfxGetVar);

        ResolveFn(kAudioPostEvent, gAudioPostEvent); // optional

        if (!okApis) {
            Log("modmenu: required Scaleform/UI APIs missing; disabled");
            return;
        }

        const bool okHooks =
            HookFn(kAdvInit,      reinterpret_cast<void*>(&HookAdvInit),      reinterpret_cast<void**>(&gAdvInitOrig)) &&
            HookFn(kAdvUpdate,    reinterpret_cast<void*>(&HookAdvUpdate),    reinterpret_cast<void**>(&gAdvUpdateOrig)) &&
            HookFn(kAdvHandleMsg, reinterpret_cast<void*>(&HookAdvHandleMsg), reinterpret_cast<void**>(&gAdvHandleOrig)) &&
            HookFn(kAdvExit,      reinterpret_cast<void*>(&HookAdvExit),      reinterpret_cast<void**>(&gAdvExitOrig)) &&
            HookFn(kAdvHelpBar,   reinterpret_cast<void*>(&HookAdvHelpBar),   reinterpret_cast<void**>(&gAdvHelpOrig));

        if (!okHooks) {
            Log("modmenu: failed to hook Options_DisplayAdvanced; disabled");
            return;
        }

        gHooksReady = true;
        Log("modmenu: native Scaleform Mod Manager ready (%zu mods discovered)", gMods.size());
    }

    bool OpenModMenu()
    {
        if (!gHooksReady || !gScreenTexMgrInst || !gQueueLoadAndPush) {
            Log("modmenu: OpenModMenu ignored (not initialized)");
            return false;
        }
        if (gHostMode == HostMode::ModManager && gActiveScreen) return true;
        if (gHostMode != HostMode::None) return false;

        void* mgr = gScreenTexMgrInst();
        if (!mgr) return false;

        gHostMode           = HostMode::ModManager;
        gModManagerActive   = true;
        gPushTickMs         = GetTickCount64();
        gActiveScreen       = nullptr;
        gActiveProviderIdx  = -1;
        gSavedModListCursor = 0;

        gQueueLoadAndPush(mgr, "Options_DisplayAdvanced", nullptr);
        Log("modmenu: queued native Scaleform Mod Manager screen");
        return true;
    }

    void CloseModMenu()
    {
        if (!gModManagerActive) return;
        void* scr = gActiveScreen;
        gHostMode          = HostMode::None;
        gModManagerActive  = false;
        SetModMenuThumbnail({});
        gActiveScreen      = nullptr;
        gActiveProviderIdx = -1;
        if (scr && gBaseOptionsExit) {
            ClearOptionsChanged(scr);
            gBaseOptionsExit(scr);
        }
    }

    bool IsModMenuActive()
    {
        return gModManagerActive;
    }

    bool OpenNativeSpawner(const SpawnMenuCategory* categories, size_t count)
    {
        if (!gHooksReady || !gScreenTexMgrInst || !gQueueLoadAndPush) {
            Log("modmenu: OpenNativeSpawner ignored (not initialized)");
            return false;
        }
        if (!categories || count == 0) return false;
        if (gHostMode == HostMode::Spawner && gActiveScreen) return true;
        if (gHostMode != HostMode::None) return false;

        void* mgr = gScreenTexMgrInst();
        if (!mgr) return false;

        gSpawnerCategories.assign(categories, categories + count);
        if (gSpawnerCatIdx < 0 || gSpawnerCatIdx >= static_cast<int>(gSpawnerCategories.size())) {
            gSpawnerCatIdx = 0;
        }

        gHostMode          = HostMode::Spawner;
        gModManagerActive  = true;
        gPushTickMs        = GetTickCount64();
        gActiveScreen      = nullptr;
        gActiveProviderIdx = -1;

        gQueueLoadAndPush(mgr, "Options_DisplayAdvanced", nullptr);
        Log("modmenu: queued native Scaleform Spawner screen (%zu categories)", count);
        return true;
    }

    void CloseNativeSpawner()
    {
        if (gHostMode != HostMode::Spawner) return;
        void* scr = gActiveScreen;
        // Guard against rapid F9 double-tap while QueueLoadAndPush is still loading the SWF
        if (!scr && (GetTickCount64() - gPushTickMs) < 500) return;

        gHostMode          = HostMode::None;
        gModManagerActive  = false;
        SetModMenuThumbnail({});
        gActiveScreen      = nullptr;
        gActiveProviderIdx = -1;
        if (scr && gBaseOptionsExit) {
            ClearOptionsChanged(scr);
            gBaseOptionsExit(scr);
        }
    }

    bool IsNativeSpawnerActive()
    {
        return gModManagerActive && gHostMode == HostMode::Spawner;
    }
}
