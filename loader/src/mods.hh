#pragma once
#include <string>
#include <vector>

namespace sdmod
{
    struct WeaponDef
    {
        std::string label;
        std::string section;      // ini section, e.g. weapon.mp40
        std::string propertyset;  // new PropertySet name (defined in one of the mod's XML files)
        bool blocked = false;     // name already existed before the mod loaded -> refused
    };

    // An inventory item the mod needs. The loader assigns it one of the engine's reserved DLC
    // slots (eINVENTORY_ITEM_DLC_01..25 that no stock data uses), stable across sessions.
    struct ItemDef
    {
        std::string key;          // token name used in the mod's XML as @ITEM:<key>@
        std::string profile;      // PropertySet with ItemName/ItemDescription/ItemCost (in the XML)
        std::string slot;         // assigned, e.g. eINVENTORY_ITEM_DLC_01
        int index = 0;            // enum value of the slot (DLC_01 = 184 .. DLC_25 = 208)
        std::string icon;         // [icons] key=IconName,PackPath (HUD weapon icon)
        std::string iconPack;
    };

    struct Mod
    {
        std::string id;
        std::string dir;                       // sdmod\mods\<id>
        std::string name;
        std::string description;
        std::vector<std::string> archives;     // .bix paths relative to the game dir
        std::vector<std::string> propertysets; // PropertySet XML files relative to the game dir
        std::vector<std::string> preload;      // game paths streamed at boot and kept resident
        std::vector<ItemDef> items;
        std::vector<std::pair<std::string, std::string>> strings; // [strings] KEY=text (no '$')
        std::vector<WeaponDef> weapons;
    };

    // Reads sdmod\mods\*\mod.ini (relative to the game directory).
    std::vector<Mod> DiscoverMods();
}
