// addr_items.hh -- GOG sdhdship.exe RVAs for the inventory-item / HUD-icon / localization / save
// paths. Each address was verified by content (disasm + xrefs). Evidence: mods/sdmod/addr/INVENTORY_ITEMS.md.
// RVAs are image-relative (add the module base). Entries marked UNVERIFIED are inferred.
#pragma once
#include <cstdint>

namespace sdmod::gog::items
{
	// ---- enum constants ---------------------------------------------------------------------
	constexpr int kNumInventoryItems   = 209;  // 0xD1, loop bound in every item loop
	constexpr int kItemDLC01           = 184;  // eINVENTORY_ITEM_DLC_01 .. DLC_25 = 208
	constexpr int kItemDLC25           = 208;
	constexpr int kItemDLC03_Reserved  = 186;  // has a stock propprofiles-manifest entry (unused by objects)
	constexpr int kStockXmlEnumEntries = 184;  // data\global\act\inventoryitems.xml has no DLC_xx entries
	constexpr int kIconSwitchMaxItem   = 160;  // GetInventoryItemIcon handles items 1..160; others -> "Invalid"/NULL

	// ---- symbol <-> enum ------------------------------------------------------------------------
	constexpr uint32_t InventoryItemSymbols        = 0x23B8540; // qSymbol[209], index == eInventoryItemEnum (filled by 0x149FEE0)
	constexpr uint32_t InventoryItemSymbols_Init   = 0x149FEE0; // dynamic initializer copying the 209 globals
	constexpr uint32_t qSymbol_CtorUidName         = 0x1621A0;  // qSymbol(this, uid, debugName)
	constexpr uint32_t InventoryItemEnum           = 0x23B79B0; // TracksEnum<eInventoryItemEnum> ("Global/Act/InventoryItems.xml")
	constexpr uint32_t InventoryItemEnum_NumTables = 0x23B79C8; // = InventoryItemEnum+0x18 (int)
	constexpr uint32_t InventoryItemEnum_Tables    = 0x23B79D0; // = +0x20, Table*[]; Table: +0x10 names[], +0x20 uids[], +0x30 aux[], +0x40 values[]
	constexpr uint32_t InventoryItemEnum_Pending   = 0x23B79E0; // = +0x30, pending-binding list head
	constexpr uint32_t PlayerBuffEnum              = 0x23B8240; // TracksEnum<ePLAYER_BUFF> (static, 12 names @0x2066700)
	constexpr uint32_t TracksEnum_CtorFile         = 0x267EC0;  // (this, const char* xmlPath) -- deferred, registered in list
	constexpr uint32_t TracksEnum_CtorStatic       = 0x267F80;  // (this, const char** names, int count, const int* values)
	constexpr uint32_t TracksEnum_Registry         = 0x23AFFE8; // intrusive list head of all TracksEnum<T>
	constexpr uint32_t TracksEnum_LoadAll          = 0x4230C0;  // (const char* root "Data\\"), called at InitGameSystems+0x4E0 (0x421BF0)
	constexpr uint32_t TracksEnum_LoadAll_CallSite = 0x421BF0;
	constexpr uint32_t TracksEnum_LoadXml          = 0x4233C0;  // per-enum XML parse ('name', 'id' attr), then resolves pending
	// bool __fastcall ResolveBinding(TracksEnum* this, Binding* b)
	//   Binding: +0x00 qNode{prev,next}; +0x10 u32 uid; +0x14 s32 value; +0x18 s32 index; +0x1C s32 aux
	//   prologue 48 89 5C 24 08 48 89 6C 24 10 48 89 74 24
	constexpr uint32_t TracksEnum_ResolveBinding   = 0x2710B0;
	// int __fastcall GetEnum(TracksEnum* this, const qSymbol* sym)   (wrapper; many callers inline it)
	constexpr uint32_t TracksEnum_GetEnum          = 0x26E490;

	// ---- item profiles -------------------------------------------------------------------------
	// bool ItemProfiles_Init(void); prologue 40 55 56 57 41 54 41 55 41 56 41 57 48 83
	constexpr uint32_t ItemProfiles_Init           = 0x5390E0;
	constexpr uint32_t ItemProfiles_InitCallSite   = 0x422C4E;
	constexpr uint32_t gItemProfiles               = 0x240DD60; // ItemProfile* [209], stride 0x38
	constexpr uint32_t kItemProfileStride          = 0x38;      // +0 flags, +4 cost, +8 buff, +0x10 caption, +0x18 name, +0x20[3] desc
	constexpr uint32_t ItemPropertyFlagSymbols     = 0x23B7D88; // qSymbol[6] eITEM_PROPERTIES_* (bit order)
	// qSymbol* __fastcall qPropertySet::Get<qSymbol>(set, const qSymbol& name, u32 depth)
	//   prologue 44 89 44 24 18 48 89 54 24 10 48 89 4C 24 (same as addr_gog.hh qPropertySet_Get_qSymbol)
	constexpr uint32_t qPropertySet_Get_qSymbol    = 0x1EA060;
	constexpr uint32_t ItemProfile_GetCaption      = 0x52B140;  // const char*(int item)
	constexpr uint32_t ItemProfile_GetName         = 0x52ED70;  // const char*(int item)
	constexpr uint32_t ItemProfile_GetDescription  = 0x52CE70;  // const char*(int item, int idx)
	constexpr uint32_t ItemProfile_GetCost         = 0x52C8A0;  // int(int item)
	constexpr uint32_t ItemProfile_HasProperty     = 0x535C60;  // bool(int item, int bit)
	constexpr uint32_t SellablePrompt_Build        = 0x543100;  // only consumer of name/caption/description

	// ---- inventory -----------------------------------------------------------------------------
	constexpr uint32_t kInv_Items                  = 0x5C;      // InventoryComponent: int m_InventoryItems[209]
	constexpr uint32_t kInv_SellableItem           = 0x3A0;
	constexpr uint32_t kInv_InfiniteSellable       = 0x3A8;
	constexpr uint32_t kInv_CheatUnlimitedAmmo     = 0x3A9;
	constexpr uint32_t InventoryComponent_AddInventoryList    = 0x520D10;
	constexpr uint32_t InventoryComponent_AddObjectToInventory = 0x520ED0; // rejects item enum 0 at 0x520FC1
	constexpr uint32_t InventoryComponent_AddQuantity         = 0x5214F0; // bool(this, int item, int qty); 0<item<0xD1, clamps to capacity
	constexpr uint32_t gInventoryItemCapacity                 = 0x240DF60; // int[209], default 1 (static init 0x536420)
	constexpr uint32_t Weapon_ApplyAmmoCapacity               = 0x5395A0; // cap[FireMode.ammoItem] = AmmoTotalCapacity
	constexpr uint32_t InventoryItemComponent_Create          = 0x546B50; // from component_InventoryItem
	constexpr uint32_t InventoryItemComponent_Ctor            = 0x5182E0;
	constexpr uint32_t InventoryItemComponent_InitFromSchema  = 0x544430; // +0x68 enum (TracksEnum), +0x6C sym, +0x70 qty
	constexpr uint32_t FireModeInfo_AmmoItemResolveSite       = 0x537A40; // AmmoInventoryItem -> TracksEnum -> FireModeInfo+4

	// ---- HUD -----------------------------------------------------------------------------------
	// bool GetInventoryItemIcon(int item, const char** outTexturePack, const char** outIconName)
	//   leaf (no .pdata); prologue FF C9 81 F9 9F 00 00 00 0F 87 28 05 00 00; default: "Invalid", NULL, true
	constexpr uint32_t GetInventoryItemIcon        = 0x5EA0F0;
	constexpr uint32_t HudWeaponSlot_IconCallSite  = 0x619F8C;  // in chunk 0x619D5A; slot+0x1C item, +0x20 icon, +0x28 pack
	constexpr uint32_t HelpPrompt_WithItemIcon     = 0x5125D0;
	constexpr uint32_t UITextureManager_LoadTexturePack = 0x5C1D20; // (mgr, const char* path, prio, cb, param)
	constexpr uint32_t Weapon_GetClipAmmo          = 0x52B450;
	constexpr uint32_t Weapon_GetClipCapacity      = 0x52B470;
	constexpr uint32_t Weapon_GetReserveClips      = 0x52B490;  // inv->m_InventoryItems[FireMode.ammoItem]

	// ---- localization --------------------------------------------------------------------------
	// const char* __fastcall UIGfxTranslator::GetString(UIGfxTranslator* this, u32 qStringHashUpper32(key w/o '$'))
	//   returns NULL if missing; prologue 48 89 5C 24 20 89 54 24 10 55 56 57 41 54
	constexpr uint32_t UIGfxTranslator_GetString       = 0xA28280;
	constexpr uint32_t UIGfxTranslator_Translate       = 0xA28390; // vtbl slot 2 (base)
	constexpr uint32_t UIGfxTranslator_LoadDictionary  = 0xA304B0; // (translator, name) -> Data\UI\Localization\<LANG>_<name>.bin
	constexpr uint32_t UIHKGFxTranslator_Translate     = 0x612F80; // vtbl slot 2 (Flash "$KEY")
	constexpr uint32_t UIHKGFxTranslator_GetString     = 0x612ED0; // vtbl slot 5 (C++), ring buffer copy
	constexpr uint32_t vtbl_UIGfxTranslator            = 0x17DDEC0;
	constexpr uint32_t vtbl_UIHKGFxTranslator          = 0x17DFA50;
	constexpr uint32_t gUIScreenManager                = 0x249C1C0; // ptr; ->+0x180 = translator
	constexpr uint32_t kUIScreenManager_Translator     = 0x180;

	// ---- saves ---------------------------------------------------------------------------------
	constexpr uint32_t gGameStatTracker            = 0x24084D0; // GameStatTracker (+0x1810 = current GameSnapshot*)
	constexpr uint32_t kSnapshot_MapInt_InventoryItems = 0xF48; // MapInt*: {uid(item symbol), qty} pairs
	constexpr uint32_t kSnapshot_ID_Equipped       = 0x238;     // propset-name IDs
	constexpr uint32_t kSnapshot_ID_WeaponEquipped = 0x23C;
	constexpr uint32_t kSnapshot_ID_WeaponStowed   = 0x240;
	constexpr uint32_t GameStat_SetInventoryItem   = 0x4C7960;  // (int item, int qty) -> MapInt[arr[item]] = qty
	constexpr uint32_t GameStat_RestoreInventory   = 0x4B7AE0;  // (InventoryComponent*) from MapInt by symbol
	constexpr uint32_t PersistentMapInt_SetValue   = 0x4BDC00;  // (map, const qSymbol*, int)
	constexpr uint32_t GameStat_ResetEquippedWeapon  = 0x4C3580; // UNVERIFIED purpose (clears saved weapon stats)
	constexpr uint32_t GameStat_ResetStowedWeapons   = 0x4C37C0; // UNVERIFIED purpose
}
