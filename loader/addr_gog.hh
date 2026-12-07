// addr_gog.hh -- Steam v1.0 sdhdship.exe RVAs (as used by the SDmodding SDK) mapped onto the
// GOG build of Sleeping Dogs: Definitive Edition (D:\Games\Sleeping Dogs Definitive Edition\sdhdship.exe).
//
// Every GOG RVA below was checked against the GOG binary (capstone disassembly + xref scans,
// scripts in mods/sdmod/scripts: gogx.py, deltarun.py, rtti_vtable.py, common_delta.py).
// "verified" == the GOG function/global was recognised by content (strings, callees, struct
// offsets, type-UID constants) -- not just by a delta landing on a .pdata function start.
// steam_rva == 0 means "GOG-only address, no SDK counterpart".
//
// Notes:
//  * .text deltas are piecewise: +0x80 (0x17Cxxx), +0xB0/+0x50/+0x3E0 (hash funcs were reordered!),
//    +0x70 (0x1E8000-0x1EB2FF and 0x1FC800-0x1FFFFF), +0xC0 (0x1EE000-0x1FC2FF), +0x150 (0x227000-0x22F000),
//    +0x250 (0x415xxx), +0x2B0 (0x424xxx), +0x260 (0x521xxx-0x556xxx, but +0x270 at 0x523Exxx-0x5249xx),
//    +0x50 (0x5B7xxx).  Never extrapolate a delta to an unlisted function -- verify it.
//  * .data/.bss globals checked here (0x235C488, 0x240E3D8, 0x240EEC0) have delta 0.
//  * .rdata vtables of the GameState classes have delta +0x148.
#pragma once
#include <cstdint>

namespace sdmod::gog
{
	struct AddrEntry
	{
		const char* name;
		uint32_t steam_rva;
		uint32_t gog_rva;
		bool verified;
	};

	// ---- Named constants (GOG RVAs) ---------------------------------------------------------

	// streamer / bigfile
	constexpr uint32_t BigFileSystem_GetFileInfoFromBigFile = 0x2299E0;
	constexpr uint32_t BigFileSystem_LoadBigFileIndex       = 0x22AC20;
	constexpr uint32_t BigFile_FindIndexByName              = 0x229D10; // GOG-only helper (callee of LoadBigFileIndex)
	constexpr uint32_t Boot_MountBigFileHelper              = 0x426E40; // GOG-only: builds "%s%s.bix", calls LoadBigFileIndex
	constexpr uint32_t Boot_MountStockArchives              = 0x425DD0; // GOG-only: ~25 calls to MountBigFileHelper
	constexpr uint32_t DataStreamer_QueueStream             = 0x22C6D0; // (handle, file, data_type, prio, flags, cb, param)
	constexpr uint32_t DataStreamer_QueueStreamMemTag       = 0x22C4B0; // (handle, file, mem_tag, data_type, prio, flags, cb, param)
	constexpr uint32_t DataStreamer_ReleaseStream           = 0x22CD30;
	constexpr uint32_t DataStreamer_GetStreamState          = 0x229E20;
	constexpr uint32_t DataStreamer_GetReadBytes            = 0x229E00;
	constexpr uint32_t DataStreamer_GetQueuedBytes          = 0x229DA0;
	constexpr uint32_t StreamFileWrapper_ReadEntireFile     = 0x22C940;
	constexpr uint32_t StreamFileWrapper_ReadEntireFileAsync= 0x22CB10;
	constexpr uint32_t LoadTexturePackHK                    = 0x425020;

	// quark checksum
	constexpr uint32_t qStringHash32      = 0x18B730;
	constexpr uint32_t qStringHash64      = 0x18B780;
	constexpr uint32_t qStringHashUpper32 = 0x18BB00;
	constexpr uint32_t qStringHashUpper64 = 0x18B7D0;

	// property sets
	constexpr uint32_t PropertySetManager_FindPropertySet        = 0x1F5620;
	constexpr uint32_t PropertySetManager_CreateOrFindPropertySet= 0x1F4740;
	constexpr uint32_t PropertySetManager_CreateTopLevelPropertySet = 0x1F4820;
	constexpr uint32_t PropertySetManager_SetRootPath            = 0x1FE670;
	constexpr uint32_t PropertySetCache_GetPropSet               = 0x1F76B0;
	constexpr uint32_t qPropertySet_AddParent_Set                = 0x1F1BF0; // AddParent(qPropertySet*)
	constexpr uint32_t qPropertySet_AddParent_Name               = 0x1F1B30; // AddParent(const qSymbol&)
	constexpr uint32_t qPropertySet_GetParentIdx                 = 0x1F7270;
	constexpr uint32_t qPropertySet_InternalAddParent            = 0x1F9820;
	constexpr uint32_t qPropertySet_Get_qPropertyList            = 0x1E9ED0;
	constexpr uint32_t qPropertySet_Get_qSymbol                  = 0x1EA060;
	constexpr uint32_t qPropertySet_Get_qSymbolUC                = 0x1EA120;
	constexpr uint32_t qPropertySet_Set_qPropertyList            = 0x1EB050;
	constexpr uint32_t qPropertyList_Get_qSymbol                 = 0x1E9FF0;
	constexpr uint32_t qResourceData_SetDebugName                = 0x17CDC0;

	// weapons
	constexpr uint32_t SimObjectWeaponPropertiesComponent_AddWeaponTypeInfosForPropertySet = 0x521710;
	constexpr uint32_t SimObjectWeaponPropertiesComponent_StaticInit = 0x550350;
	constexpr uint32_t SimObjectWeaponPropertiesComponent_sNumWeaponTypeInfos = 0x240E3D8; // u32
	constexpr uint32_t SimObjectWeaponPropertiesComponent_sWeaponTypeInfos    = 0x240EEC0; // WeaponTypeInfo[120], stride 0x18
	constexpr uint32_t WeaponTypeInfo_InitFromPropertySet = 0x538F70;
	constexpr uint32_t FireModeInfo_InitFromPropertySet   = 0x536D80;

	// boot / game states / hook points
	constexpr uint32_t InitGameSystems                 = 0x421710; // GOG-only (big boot init, called once from 0xA40509)
	constexpr uint32_t InitGameSystems_CallRaxHookSite = 0x422929; // 12 bytes: call nullsub; xor ecx,ecx; call nullsub
	constexpr uint32_t InitGameSystems_WeaponStaticInitCall = 0x422108; // call StaticInit (propsets already loaded)
	constexpr uint32_t Nullsub_9D0B0                   = 0x09D0B0; // "ret 0" -- profiler-marker stub called all over boot
	constexpr uint32_t vtbl_GameStateInGame            = 0x1784BD8;
	constexpr uint32_t vtbl_GameStateLoadGame          = 0x17847E8;
	constexpr uint32_t vtbl_GameStateChangeLocation    = 0x1784CC8;
	constexpr uint32_t GameStateInGame_Slot2           = 0x411670; // SDK "OnEnter" slot (+0x10); takes dt, spawns player if missing

	// spawning / sim
	constexpr uint32_t SpawnInfoInterface_SpawnObject_NameXform  = 0x5B7320; // (qSymbol name, qSymbol setName, qMatrix44 xform, prio, layer, spawnerSO)
	constexpr uint32_t SpawnInfoInterface_SpawnObject_Name       = 0x5B7360; // (qSymbol name, qSymbol setName, prio, layer, spawnerSO, owner)
	constexpr uint32_t SpawnInfoInterface_SpawnObject_SetXform   = 0x5B73A0; // (qSymbol name, qPropertySet* set, qMatrix44 xform, prio, layer, spawnerSO)
	constexpr uint32_t SpawnInfoInterface_SpawnObject_Set        = 0x5B7460; // (qSymbol name, qPropertySet* set, prio, layer, spawnerSO, owner)
	constexpr uint32_t SimObjectUtility_Teleport                 = 0x556AD0;
	constexpr uint32_t SimObjectUtility_CreateAndAttachProp      = 0x524150;
	constexpr uint32_t LotusPatch_AttachableProps_Site1          = 0x5242CB; // 6-byte je; LotusPatch writes EB 04
	constexpr uint32_t LotusPatch_AttachableProps_Site2          = 0x524622; // short je; LotusPatch writes EB
	constexpr uint32_t gLocalPlayer                              = 0x235C488; // SimObjectCharacter*
	constexpr uint32_t GetLocalPlayer                            = 0x360930; // GOG-only fn: mov rax,[0x235C488]; ret

	// ---- Full table ---------------------------------------------------------------------------

	constexpr AddrEntry kTable[] = {
		// name                                              steam      gog        verified
		{ "BigFileSystem::GetFileInfoFromBigFile",            0x229890,  0x2299E0,  true  }, // strips ./\, '/'->'\', hashes, looks up entry
		{ "BigFileSystem::LoadBigFileIndex",                  0x22AAD0,  0x22AC20,  true  }, // (name, bool dbgnames); 0x229D10 lookup -> sets BIGFileIndex::mState(+0x78)=1; called by 0x426E40 ("%s%s.bix")
		{ "DataStreamer::GetQueuedBytes",                     0x229C50,  0x229DA0,  true  }, // iterates stream list 0x2374CC0, sums StreamInfo +0x5C/+0x60/+0x80/+0x84 when state 2..3
		{ "DataStreamer::GetReadBytes",                       0x229CB0,  0x229E00,  true  }, // leaf: mImpl(+0x20) ? sum of same 4 fields : 0
		{ "DataStreamer::GetStreamState",                     0x229CD0,  0x229E20,  true  }, // leaf: mImpl(+0x20) ? mImpl->mStateCurrent(+0x40) : STATE_EMPTY(1)
		{ "DataStreamer::QueueStream(mem_tag)",               0x22C360,  0x22C4B0,  true  }, // target of the no-tag thunk below; arg layout matches
		{ "DataStreamer::QueueStream",                        0x22C580,  0x22C6D0,  true  }, // thunk: shifts args, inserts mem_tag=-1, calls 0x22C4B0
		{ "StreamFileWrapper::ReadEntireFile",                0x22C7F0,  0x22C940,  true  }, // calls GetFileInfoFromBigFile 0x2299E0, refs 'StreamReadOp'
		{ "StreamFileWrapper::ReadEntireFileAsync",           0x22C9C0,  0x22CB10,  true  }, // 'AsyncFileRead' 0x68-byte op; (file, queueClass, cb, param, pool, flags, tag); queues via 0x22C760
		{ "DataStreamer::ReleaseStream",                      0x22CBE0,  0x22CD30,  true  }, // unlinks Handle, _mTargetState(+0x2C)=EMPTY, clears +0x10/+0x18/+0x20, returns 1
		{ "LoadTexturePackHK",                                0x424D70,  0x425020,  true  }, // calls QueueStream 0x22C6D0 (delta anchor for 0x42xxxx)

		{ "qStringHash32",                                    0x18B680,  0x18B730,  true  }, // leaf CRC32 (table 0x203B4E0, poly 0x04C11DB7), ~11.9k call sites
		{ "qStringHash64",                                    0x18B6D0,  0x18B780,  true  }, // leaf, qword table, shr 8
		{ "qStringHashUpper32",                               0x18B720,  0x18BB00,  true  }, // leaf, 'a'..'z' -0x20 then CRC32 table 0x203B4E0, ~13.4k call sites (MOVED: delta +0x3E0)
		{ "qStringHashUpper64",                               0x18B780,  0x18B7D0,  true  }, // leaf, toupper + qword table (delta +0x50)

		{ "qResourceData::SetDebugName",                      0x17CD40,  0x17CDC0,  true  }, // memset(this+0x34,0,0x24) then bounded copy (mDebugName[36] @0x34)
		{ "qPropertyList::Get<qSymbol>(idx)",                 0x1E9F80,  0x1E9FF0,  true  }, // checks mElementTypeUID(+0x18)==0x16, idx < +0x28
		{ "qPropertySet::Get<qPropertyList>",                 0x1E9E60,  0x1E9ED0,  true  }, // GetValuePtr(type 0x19=UID_list) + qOffset64 resolve
		{ "qPropertySet::Get<qSymbol>",                       0x1E9FF0,  0x1EA060,  true  }, // GetValuePtr 0x1F8F40, type 0x16
		{ "qPropertySet::Get<qSymbolUC>",                     0x1EA0B0,  0x1EA120,  true  }, // GetValuePtr 0x1F8F40, type 0x17
		{ "qPropertySet::Set(qPropertyList*)",                0x1EAFE0,  0x1EB050,  true  }, // SetInternal-path 0x1EB650 with type 0x19
		{ "qPropertySet::AddParent(const qSymbol&)",          0x1F1A70,  0x1F1B30,  true  }, // GetParentIdx==-1 -> InternalAddParent; returns mNumParents(+0x46)
		{ "qPropertySet::AddParent(qPropertySet*)",           0x1F1B30,  0x1F1BF0,  true  }, // gets parent name, calls 0x1F1B30
		{ "PropertySetManager::CreateOrFindPropertySet",      0x1F4680,  0x1F4740,  true  }, // GetPropSet 0x1F76B0, else CreateTopLevelPropertySet 0x1F4820 + cache add
		{ "PropertySetManager::CreateTopLevelPropertySet",    0x1F4760,  0x1F4820,  true  }, // callee of CreateOrFind (consistent +0xC0)
		{ "PropertySetManager::FindPropertySet",              0x1F5560,  0x1F5620,  true  }, // thunk -> PropertySetCache::GetPropSet 0x1F76B0
		{ "qPropertySet::GetParentIdx",                       0x1F71B0,  0x1F7270,  true  }, // callee of AddParent(name)
		{ "PropertySetCache::GetPropSet",                     0x1F75F0,  0x1F76B0,  true  }, // callee of Find/CreateOrFind
		{ "qPropertySet::InternalAddParent",                  0x1F9760,  0x1F9820,  true  }, // grows parent array, alloc tag 'qPropertySetHandle'
		{ "PropertySetManager::SetRootPath",                  0x1FE600,  0x1FE670,  true  }, // called by InitGameSystems with 'Data\CheckedIn\Common\Data\PropertySets\'

		{ "SimObjectWeaponPropertiesComponent::AddWeaponTypeInfosForPropertySet", 0x5214B0, 0x521710, true }, // recursive; sNum<0x78; &sWeaponTypeInfos[n*0x18]; calls 0x538F70
		{ "SimObjectUtility::CreateAndAttachProp",            0x523EE0,  0x524150,  true  }, // 'attachableProp:%x', calls SpawnObject 0x5B7460
		{ "LotusPatch attachableprops site 1 (EB 04)",        0x52405B,  0x5242CB,  true  }, // 6-byte je; EB 04 lands exactly on next insn 0x5242D1
		{ "LotusPatch attachableprops site 2 (EB)",           0x5243B2,  0x524622,  true  }, // je short testing deletePhysicsFails (r12b)
		{ "FireModeInfo::InitFromPropertySet",                0x536B20,  0x536D80,  true  }, // callee of WeaponTypeInfo::InitFromPropertySet
		{ "WeaponTypeInfo::InitFromPropertySet",              0x538D10,  0x538F70,  true  }, // frees mFireModes[], reads props->mName(+0x40), new FireModeInfo + 0x536D80
		{ "SimObjectWeaponPropertiesComponent::StaticInit",   0x5500F0,  0x550350,  true  }, // 'object-manifest' -> 5 nested lists -> 0x521710; called at 0x422108
		{ "SimObjectUtility::Teleport",                       0x556870,  0x556AD0,  true  }, // allocs 'TeleportEvent' (0x90) with SimObject+0x40 name, xform
		{ "SpawnInfoInterface::SpawnObject(sym,sym,xform)",   0x5B72D0,  0x5B7320,  true  }, // resolve set by symbol (0x1F7BF0) then jmp 0x5B73A0 keeping xform
		{ "SpawnInfoInterface::SpawnObject(sym,sym,prio)",    0x5B7310,  0x5B7360,  true  }, // resolve set then jmp 0x5B7460; used by game to spawn 'PlayerOne_Havok'
		{ "SpawnInfoInterface::SpawnObject(sym,set,xform)",   0x5B7350,  0x5B73A0,  true  }, // create SceneObjectProperties 0x23A420, prio!=5 -> layer, 0x5B29F0(xform)
		{ "SpawnInfoInterface::SpawnObject(sym,set,prio)",    0x5B7410,  0x5B7460,  true  }, // same with xform=0 and optional owner link

		{ "gLocalPlayer (SimObjectCharacter*)",               0x235C488, 0x235C488, true  }, // GetLocalPlayer fn 0x360930 returns it; 201 refs; null -> spawn player
		{ "SimObjectWeaponPropertiesComponent::sNumWeaponTypeInfos", 0x240E3D8, 0x240E3D8, true }, // read/inc in 0x521710
		{ "SimObjectWeaponPropertiesComponent::sWeaponTypeInfos",    0x240EEC0, 0x240EEC0, true }, // lea base in 0x521710, stride 0x18, cap 120
		{ "vtbl GameStateLoadGame",                           0x17846A0, 0x17847E8, true  }, // RTTI .?AVGameStateLoadGame@UFG@@
		{ "vtbl GameStateInGame",                             0x1784A90, 0x1784BD8, true  }, // RTTI .?AVGameStateInGame@UFG@@; slot +0x10 = 0x411670
		{ "vtbl GameStateChangeLocation",                     0x1784B80, 0x1784CC8, true  }, // RTTI .?AVGameStateChangeLocation@UFG@@

		// Hook site: GOG semantics verified (after stock .bix mounts @0x421B14, propset root @0x421E70,
		// weapon StaticInit @0x422108; the 12 bytes are two nullsub calls so I_CallRax can overwrite them
		// without calling an original). Correspondence to Steam 0x422691 is INFERRED: it is the only
		// 12-byte nullsub pair in the window bracketed by the measured deltas (+0x250..+0x2B0).
		{ "SDK::Hook::I_InitGameSystems call-rax site",       0x422691,  0x422929,  false },

		// GOG-only (no SDK RVA)
		{ "InitGameSystems (boot init)",                      0,         0x421710,  true  }, // 'UserOptions.xml', 'Sleeping Dogs: Definitive Edition[PC64-Ship]', propsets, ...
		{ "Boot: mount stock archives",                       0,         0x425DD0,  true  }, // called from InitGameSystems @0x421B14; ~25 x 0x426E40
		{ "Boot: MountBigFile helper",                        0,         0x426E40,  true  }, // 0x426CE0 formats '%s%s.bix', then LoadBigFileIndex(name, dbg)
		{ "BigFile find-index-by-name",                       0,         0x229D10,  true  }, // qStringHash32(name) -> BIGFileInventory @0x23773B0
		{ "GetLocalPlayer()",                                 0,         0x360930,  true  }, // mov rax,[0x235C488]; ret
	};

	constexpr uint32_t FromSteam(uint32_t steam_rva)
	{
		for (const auto& e : kTable)
			if (e.steam_rva == steam_rva && e.steam_rva != 0) return e.gog_rva;
		return 0;
	}
}
