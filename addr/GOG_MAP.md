# Steam v1.0 → GOG `sdhdship.exe` address map

The table in code is `loader/addr_gog.hh`, which has named constants plus `kTable` and `FromSteam()`.
"Verified" means the GOG function or global was recognised by its content: strings, callees, struct offsets, type-UID constants or RTTI. A delta that merely lands on a `.pdata` start does not count.

Scripts are in `scripts/`:
- `gogx.py`: xref, string, call-site and disasm helpers. Import it with `sys.path.append`. Do not use `insert(0)`, because the local `dis.py` shadows the stdlib `dis` that capstone imports.
- `deltarun.py`: shows the candidate deltas for every SDK RVA in a range.
- `rtti_vtable.py`: finds a vtable from its MSVC RTTI name.
- `common_delta.py`, `dis.py`: the older helpers.

## Delta notes
The .text deltas are piecewise. Never extrapolate one; verify each address.

| Steam range | delta |
|---|---|
| 0x17Cxxx | +0x80 |
| 0x18B680 hash funcs | +0xB0 / +0x50 / **+0x3E0** (reordered) |
| 0x1E8000–0x1EB2FF | +0x70 |
| 0x1EE000–0x1FC2FF | +0xC0 |
| 0x1FC800–0x1FFFFF | +0x70 |
| 0x227000–0x22F000 | +0x150 |
| 0x415xxx | +0x250 |
| 0x424xxx | +0x2B0 |
| 0x521xxx–0x556xxx | +0x260 (but +0x270 around 0x523E00–0x5249FF) |
| 0x5B7xxx | +0x50 |
| .data 0x235C488 / 0x240E3D8 / 0x240EEC0 | **0** |
| .rdata GameState vtables | +0x148 |

## Table

| Name | Steam | GOG | Δ | V | Evidence |
|---|---|---|---|---|---|
| BigFileSystem::GetFileInfoFromBigFile | 0x229890 | 0x2299E0 | +0x150 | ✔ | strips `./\`, `/`→`\`, hashes, looks up the entry (earlier session) |
| BigFileSystem::LoadBigFileIndex | 0x22AAD0 | 0x22AC20 | +0x150 | ✔ | (name, dbg). The 0x229D10 lookup sets BIGFileIndex::mState(+0x78)=ENABLED, otherwise it loads the index. Called by 0x426E40 (`%s%s.bix`) |
| DataStreamer::GetQueuedBytes | 0x229C50 | 0x229DA0 | +0x150 | ✔ | sums StreamInfo +0x5C/+0x60/+0x80/+0x84 when state is 2..3 |
| DataStreamer::GetReadBytes | 0x229CB0 | 0x229E00 | +0x150 | ✔ | leaf: mImpl(+0x20) ? sum of the same fields : 0 |
| DataStreamer::GetStreamState | 0x229CD0 | 0x229E20 | +0x150 | ✔ | leaf: mImpl ? mImpl->mStateCurrent(+0x40) : STATE_EMPTY |
| DataStreamer::QueueStream (mem_tag) | 0x22C360 | 0x22C4B0 | +0x150 | ✔ | target of the no-tag thunk; arg layout matches |
| DataStreamer::QueueStream | 0x22C580 | 0x22C6D0 | +0x150 | ✔ | thunk that inserts mem_tag=-1 → 0x22C4B0 |
| StreamFileWrapper::ReadEntireFile | 0x22C7F0 | 0x22C940 | +0x150 | ✔ | calls 0x2299E0, references `StreamReadOp` |
| StreamFileWrapper::ReadEntireFileAsync | 0x22C9C0 | 0x22CB10 | +0x150 | ✔ | `AsyncFileRead` op; (file, queueClass, cb, param, pool, flags, tag) |
| DataStreamer::ReleaseStream | 0x22CBE0 | 0x22CD30 | +0x150 | ✔ | unlinks the Handle, sets _mTargetState(+0x2C)=EMPTY, clears +0x10/+0x18/+0x20 |
| LoadTexturePackHK | 0x424D70 | 0x425020 | +0x2B0 | ✔ | calls QueueStream 0x22C6D0 |
| qStringHash32 | 0x18B680 | 0x18B730 | +0xB0 | ✔ | CRC32 table 0x203B4E0 (0x04C11DB7), about 11.9k callers |
| qStringHash64 | 0x18B6D0 | 0x18B780 | +0xB0 | ✔ | qword table, shr 8 |
| qStringHashUpper32 | 0x18B720 | **0x18BB00** | +0x3E0 | ✔ | toupper + CRC32 table, about 13.4k callers. **Moved** |
| qStringHashUpper64 | 0x18B780 | 0x18B7D0 | +0x50 | ✔ | toupper + qword table |
| qResourceData::SetDebugName | 0x17CD40 | 0x17CDC0 | +0x80 | ✔ | memset(this+0x34, 0, 36) then copy |
| qPropertyList::Get\<qSymbol\>(idx) | 0x1E9F80 | 0x1E9FF0 | +0x70 | ✔ | elem type(+0x18)==0x16, idx<+0x28 |
| qPropertySet::Get\<qPropertyList\> | 0x1E9E60 | 0x1E9ED0 | +0x70 | ✔ | GetValuePtr type 0x19 + offset resolve |
| qPropertySet::Get\<qSymbol\> | 0x1E9FF0 | 0x1EA060 | +0x70 | ✔ | type 0x16 |
| qPropertySet::Get\<qSymbolUC\> | 0x1EA0B0 | 0x1EA120 | +0x70 | ✔ | type 0x17 |
| qPropertySet::Set(qPropertyList*) | 0x1EAFE0 | 0x1EB050 | +0x70 | ✔ | type 0x19 |
| qPropertySet::AddParent(const qSymbol&) | 0x1F1A70 | 0x1F1B30 | +0xC0 | ✔ | GetParentIdx==-1 → InternalAddParent; returns mNumParents(+0x46) |
| qPropertySet::AddParent(qPropertySet*) | 0x1F1B30 | 0x1F1BF0 | +0xC0 | ✔ | gets the name, then calls 0x1F1B30 |
| PropertySetManager::CreateOrFindPropertySet | 0x1F4680 | 0x1F4740 | +0xC0 | ✔ | GetPropSet, otherwise CreateTopLevel 0x1F4820 + cache add |
| PropertySetManager::CreateTopLevelPropertySet | 0x1F4760 | 0x1F4820 | +0xC0 | ✔ | callee of the entry above |
| PropertySetManager::FindPropertySet | 0x1F5560 | 0x1F5620 | +0xC0 | ✔ | thunk → GetPropSet 0x1F76B0 |
| qPropertySet::GetParentIdx | 0x1F71B0 | 0x1F7270 | +0xC0 | ✔ | callee of AddParent |
| PropertySetCache::GetPropSet | 0x1F75F0 | 0x1F76B0 | +0xC0 | ✔ | callee of Find and CreateOrFind |
| qPropertySet::InternalAddParent | 0x1F9760 | 0x1F9820 | +0xC0 | ✔ | alloc tag `qPropertySetHandle` |
| PropertySetManager::SetRootPath | 0x1FE600 | 0x1FE670 | +0x70 | ✔ | boot passes `Data\CheckedIn\Common\Data\PropertySets\` |
| SOWeaponPropsComp::AddWeaponTypeInfosForPropertySet | 0x5214B0 | 0x521710 | +0x260 | ✔ | recursive; sNum<0x78; stride 0x18; calls 0x538F70 |
| SimObjectUtility::CreateAndAttachProp | 0x523EE0 | 0x524150 | +0x270 | ✔ | `attachableProp:%x`, calls SpawnObject |
| LotusPatch attachableprops patch 1 / 2 | 0x52405B / 0x5243B2 | 0x5242CB / 0x524622 | +0x270 | ✔ | 6-byte je (EB 04 → next insn) / short je on deletePhysicsFails |
| FireModeInfo::InitFromPropertySet | 0x536B20 | 0x536D80 | +0x260 | ✔ | callee of the entry below |
| WeaponTypeInfo::InitFromPropertySet | 0x538D10 | 0x538F70 | +0x260 | ✔ | frees fire modes, reads props->mName(+0x40), builds FireModeInfo |
| SOWeaponPropsComp::StaticInit | 0x5500F0 | 0x550350 | +0x260 | ✔ | `object-manifest` → lists → 0x521710; called at 0x422108 |
| SimObjectUtility::Teleport | 0x556870 | 0x556AD0 | +0x260 | ✔ | `TeleportEvent` |
| SpawnObject(sym name, sym set, xform, …) | 0x5B72D0 | 0x5B7320 | +0x50 | ✔ | resolves the set, then jmp 0x5B73A0 |
| SpawnObject(sym name, sym set, prio, …) | 0x5B7310 | 0x5B7360 | +0x50 | ✔ | resolves the set, then jmp 0x5B7460; the game uses it for `PlayerOne_Havok` |
| SpawnObject(sym name, qPropertySet*, xform, …) | 0x5B7350 | 0x5B73A0 | +0x50 | ✔ | SceneObjectProperties create 0x23A420 → 0x5B29F0(xform) |
| SpawnObject(sym name, qPropertySet*, prio, …) | 0x5B7410 | 0x5B7460 | +0x50 | ✔ | same as above with xform=0 + owner |
| gLocalPlayer | 0x235C488 | 0x235C488 | 0 | ✔ | read by GetLocalPlayer 0x360930; 201 refs |
| sNumWeaponTypeInfos | 0x240E3D8 | 0x240E3D8 | 0 | ✔ | read and incremented in 0x521710 |
| sWeaponTypeInfos[120] | 0x240EEC0 | 0x240EEC0 | 0 | ✔ | base in 0x521710 |
| vtbl GameStateLoadGame / InGame / ChangeLocation | 0x17846A0 / 0x1784A90 / 0x1784B80 | 0x17847E8 / 0x1784BD8 / 0x1784CC8 | +0x148 | ✔ | RTTI COL. InGame slot +0x10 = 0x411670 |
| I_InitGameSystems call-rax site | 0x422691 | 0x422929 | +0x298 | **UNVERIFIED** (inferred) | see the hook section |

GOG-only (no SDK counterpart):
- InitGameSystems 0x421710
- stock-archive mount 0x425DD0
- MountBigFile helper 0x426E40
- find-index 0x229D10
- GetLocalPlayer() 0x360930
- nullsub 0x9D0B0

## Hook point (item 7)
InitGameSystems is at GOG 0x421710 and is called once from 0xA40509. Its order:
1. 0x421B14 calls 0x425DD0, which mounts every stock `.bix` through 0x426E40 → LoadBigFileIndex.
2. 0x421E70 calls SetRootPath(PropertySets).
3. Later loads follow.
4. 0x422108 calls weapon StaticInit, so `sWeaponTypeInfos` is filled.
5. UI and Global.BIN load.
6. **0x422929** is the hook site.

The bytes at 0x422929 are `call 0x9D0B0; xor ecx,ecx; call 0x9D0B0`, which is exactly 12 bytes, and 0x9D0B0 is `ret 0`. LotusPatch's `I_CallRax` writes 12 bytes there and never calls an original. So these bytes are a drop-in equivalent of Steam 0x422691.

The Steam correspondence is inferred. Measured deltas bracket the site at +0x250 to +0x2B0, and this is the only 12-byte nullsub pair in that window. On the GOG side, the timing is verified.

There is a safer alternative that needs no byte patch: MinHook InitGameSystems (0x421710) and run the init code after the original returns.

GameStateInGame vtable slot +0x10 (0x411670) is what LotusPatch calls "OnEnter". It takes a delta-time argument and spawns the player when GetLocalPlayer() is null. Treat it as a per-frame or state callback, not a one-shot.

## Not done / failed
- Every requested item is mapped and verified, except that the Steam↔GOG correspondence of the InitGameSystems hook site is only inferred.
- Not mapped (not requested): qDataHash32/64 (0x182B70/0x182BC0) and the skipintroscreens patch sites. Steam 0x420C82 does not match at +0x250, so those patches must not be applied blindly.
