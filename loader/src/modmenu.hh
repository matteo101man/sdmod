#pragma once
#include "mods.hh"
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

struct IDXGISwapChain;

namespace sdmod
{
    struct SpawnMenuCategory;
    enum class ModSettingKind
    {
        Toggle,  // Native Scaleform OptionList_AddTxt2Option (OFF/ON or custom 2 labels)
        Spinner, // Native Scaleform OptionList_AddSpinnerOption (< option >)
        Action,  // Native Scaleform OptionList_AddTxt1Option (Accept/Click invokes callback)
    };

    struct ModSettingItem
    {
        std::string label;
        std::string description;
        ModSettingKind kind = ModSettingKind::Toggle;

        // Toggle labels (index 1 = offLabel, index 2 = onLabel in Flash)
        std::string offLabel = "OFF";
        std::string onLabel = "ON";

        // Spinner labels (0-based index in Flash)
        std::vector<std::string> options;

        // Action value text shown on the right side of Txt1 slot
        std::string actionText = "SELECT";

        // Live state callbacks (auto-persist inside setter)
        std::function<bool()> getBool;
        std::function<void(bool)> setBool;
        std::function<int()> getIndex;
        std::function<void(int)> setIndex;
        std::function<void()> onActivate;
    };

    struct ModSettingsProvider
    {
        std::string modId;       // Matches Mod::id (e.g. "gore", "infantryai", "expanded_movesets")
        std::string displayName; // Fallback title if mod isn't in gMods
        std::string pageTitle;   // Header shown on the native Settings screen (e.g. "GORE SETTINGS")
        std::string summary;     // Hover description shown on the Mod Manager index page

        // Optional enabled-status query shown in Mod Manager list (e.g. "ON" / "OFF")
        std::function<bool()> isEnabled;

        // Populates the native settings rows for this mod
        std::function<void(std::vector<ModSettingItem>& out)> buildItems;

        // Optional Reset Defaults callback (invoked from Reset Defaults row or HelpBar button)
        std::function<void()> onResetDefaults;
    };

    // Initializes native Scaleform hooks on Options_DisplayAdvanced and stores the installed mod list.
    void InstallModMenu(const std::vector<Mod>& mods);

    // Registers a configurable mod's native settings page (may be called before or after InstallModMenu).
    void RegisterModSettingsProvider(ModSettingsProvider provider);

    // Ensures sdmod\cache\modmanager_pause.xml exists on disk and returns its game-relative path.
    const char* EnsureModManagerPauseXml();

    // Opens the native Scaleform Mod Manager screen (pushed onto UIScreenManager stack).
    bool OpenModMenu();
    void CloseModMenu();
    bool IsModMenuActive();
    void SetModMenuThumbnail(const std::string& path);
    void DrawModMenuThumbnail(IDXGISwapChain* chain);

    // Opens the native Scaleform F9 Spawner screen (shares the Options_DisplayAdvanced host).
    bool OpenNativeSpawner(const SpawnMenuCategory* categories, size_t count);
    void CloseNativeSpawner();
    bool IsNativeSpawnerActive();
}
