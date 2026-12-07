// Engine functions the loader calls or hooks. Steam RVAs are the SDmodding SDK's; GOG RVAs and
// evidence are in loader/addr_gog.hh and addr/GOG_MAP.md. Prologue bytes are checked before use.
#pragma once
#include "game.hh"

namespace sdmod::eng
{
    // archives
    inline constexpr Func LoadBigFileIndex = { "BigFileSystem::LoadBigFileIndex", 0x22AAD0, 0x22AC20, "40 57 48 81 EC B0 00 00 00" };
    // (handle, file, data_type, priority, flags, callback, param); boot loads use prio 0x2000, flags 7
    inline constexpr Func QueueStream = { "DataStreamer::QueueStream", 0x22C580, 0x22C6D0, "48 83 EC 48 48 8B 84 24 80 00 00 00 48 89" };
    // boot: mounts stock .bix, loads PropertySets, weapon StaticInit (call at GOG 0x422108),
    // ItemProfiles init (call at GOG 0x422C4E), UI/Global.BIN
    inline constexpr Func InitGameSystems = { "InitGameSystems", 0, 0x421710, "48 8B C4 55 57 41 56 48 8D A8 E8 F9 FF FF" };
    inline constexpr Func WeaponStaticInit = { "SimObjectWeaponPropertiesComponent::StaticInit", 0x5500F0, 0x550350, "40 53 57 48 83 EC 38 48 C7 44 24 20 FE FF" };
    // builds ItemProfiles (global 0x240DD60, 209 x 0x38) from PropertySet propprofiles-manifest
    inline constexpr Func ItemProfilesInit = { "ItemProfiles init (propprofiles-manifest)", 0, 0x5390E0, "40 55 56 57 41 54 41 55 41 56 41 57 48 83" };
    // per-frame while in game (GameStateInGame vtable slot +0x10, (this, float dt))
    inline constexpr Func GameStateInGameUpdate = { "GameStateInGame::Update(slot2)", 0, 0x411670, "40 53 48 83 EC 50 48 C7 44 24 30 FE FF FF" };
    // property sets
    inline constexpr Func NewLoadXML = { "PropertySetManager::NewLoadXML", 0x1FA250, 0x1FA310, "48 89 54 24 10 48 89 4C 24 08 48 81 EC A8" };
    inline constexpr Func FindPropertySet = { "PropertySetManager::FindPropertySet", 0x1F5560, 0x1F5620, "48 89 4C 24 08 48 83 EC 38" };
    // qSymbol* qPropertySet::Get<qSymbol>(set, const qSymbol& name, depth) (ItemProfiles passes 1)
    inline constexpr Func GetSymbol = { "qPropertySet::Get<qSymbol>", 0x1E9FF0, 0x1EA060, "44 89 44 24 18 48 89 54 24 10 48 89 4C 24" };
    // items / HUD / text (evidence: addr/INVENTORY_ITEMS.md, loader/src/addr_items.hh)
    // bool TracksEnum::ResolveBinding(TracksEnum* this, Binding* b); b +0x10 uid, +0x14 value.
    // InventoryItems.xml (TracksEnum at 0x23B79B0) lists only 184 items, so DLC_xx names miss.
    inline constexpr Func ResolveBinding = { "TracksEnum::ResolveBinding", 0, 0x2710B0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24" };
    inline constexpr uint32_t kInventoryItemEnum = 0x23B79B0;    // TracksEnum<eInventoryItemEnum>
    inline constexpr uint32_t kInventoryItemSymbols = 0x23B8540; // qSymbol[209] by enum value
    inline constexpr int kItemDLC01 = 184, kItemDLC25 = 208;
    // bool GetInventoryItemIcon(int item, const char** icon_pack_path, const char** icon_name)
    inline constexpr Func GetInventoryItemIcon = { "GetInventoryItemIcon", 0, 0x5EA0F0, "FF C9 81 F9 9F 00 00 00 0F 87 28 05 00 00" };
    // const char* UIGfxTranslator::GetString(this, u32 qStringHashUpper32(key without '$')); NULL on miss
    inline constexpr Func TranslatorGetString = { "UIGfxTranslator::GetString", 0, 0xA28280, "48 89 5C 24 20 89 54 24 10 55 56 57 41 54" };
    // weapons
    inline constexpr Func AddWeaponTypeInfos = { "SimObjectWeaponPropertiesComponent::AddWeaponTypeInfosForPropertySet", 0x5214B0, 0x521710, "48 89 5C 24 10 48 89 6C 24 18" };
    inline constexpr Func WeaponTypeInfoInit = { "WeaponTypeInfo::InitFromPropertySet", 0x538D10, 0x538F70, "40 57 41 56 41 57 48 83 EC 30 48 C7 44 24" };
    inline constexpr uint32_t kNumWeaponTypeInfos = 0x240E3D8; // u32, same RVA in Steam and GOG
    inline constexpr uint32_t kWeaponTypeInfos = 0x240EEC0;    // WeaponTypeInfo[120], stride 0x18
    // spawning / player
    inline constexpr Func SpawnObjectSetXform = { "SpawnInfoInterface::SpawnObject(name,set,xform)", 0x5B7350, 0x5B73A0, "48 89 5C 24 08 48 89 6C 24 10" };
    inline constexpr uint32_t kLocalPlayer = 0x235C488; // SimObjectCharacter*, same RVA in Steam and GOG

    // layouts (SDK headers): SimObject::m_pTransformNodeComponent +0x58,
    // TransformNodeComponent::mWorldTransform +0x80 (qMatrix44: row 0 forward, row 2 up, row 3 pos)
    inline constexpr uint32_t kSimObjectTransform = 0x58;
    inline constexpr uint32_t kTransformWorld = 0x80;

    struct qSymbol { uint32_t mUID; };
    struct qMatrix44 { float m[4][4]; };

    // DataStreamer::Handle (SDK streamer/datastreamer.hh): qNode prev/next, callback, param,
    // impl, u16 flags (DEFAULT 3), u16 priority, u16 target state (EMPTY 1)
    struct StreamHandle
    {
        StreamHandle* prev; StreamHandle* next;
        void* callback; void* param; void* impl;
        uint16_t flags, priority, target_state, pad;
        StreamHandle() : prev(this), next(this), callback(nullptr), param(nullptr), impl(nullptr), flags(3), priority(0x2000), target_state(1), pad(0) {}
    };
    static_assert(sizeof(StreamHandle) == 0x30, "Handle layout");
}
