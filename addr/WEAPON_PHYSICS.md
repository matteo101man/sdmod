# Weapon physics after SpawnObject (GOG `sdhdship.exe`)

This was found by reading the exe only. Nothing was run in game. All RVAs are GOG unless marked Steam.

## TL;DR

Weapons do not get physics from a property-set component. No weapon `.xml` has `default-component-RigidBody` or `CollisionModelName`. Their Havok body comes from the model rig's bone-collision table. `BaseAnimationComponent::OnAttach` builds it as a `RigidBodyComponent` during the spawn.

The body's motion type is the one stored in its `PhysicsObjectProperties` asset data. After that, the game only changes it through attach and detach:

* **Attach to a hand** (`Creature::MakeAttachment`, `InventoryComponent::Equip`) → `RigidBody::SetMotionType(0x100)` (hard keyframed).
* **Drop / disarm / death** (`InventoryComponent::UnEquip` → `Creature::RemoveAttachment` → `Attachment::Detach` vfunc) → `RigidBody::SetMotionType(0x80)` (simulated). This also calls Havok `setMotionType(DYNAMIC, DO_ACTIVATE)` and `hkpEntity::activate`.

A weapon from `SpawnObject` was never attached, so it never received the `SetMotionType(0x80)` that a drop performs. **The fix is to do what the detach does:** after `SpawnObject` returns, walk every `RigidBodyComponent` on the new SimObject and call `RigidBody::SetMotionType(rb, 0x80)`. To make sure Havok re-activates the body, call `SetMotionType(rb, 0x100)` first. `SetMotionType` returns early when the mode is unchanged. The game's own sequence for a weapon is also 0x100 (Encounter spawn → equip), then 0x80 (drop).

## Recommended call sequence

```cpp
// GOG RVAs
using GetCompOfType_t  = SimComponent* (__fastcall*)(SimObject*, u32 typeUid);                               // 0x190A60
using GetCompNext_t    = SimComponent* (__fastcall*)(SimObject*, u32 typeUid, u32 subType /*0*/, SimComponent* prev); // 0x190AC0
using SetMotionType_t  = void (__fastcall*)(void* rigidBody, u32 mode);                                    // 0xB15A0
using SetVelocity_t    = void (__fastcall*)(void* rigidBody, const qVector3& v);                           // 0xB28F0 (optional)
using SetTransform_t   = void (__fastcall*)(void* rigidBody, const qMatrix44& m);                          // 0xB26D0 (optional)

SimObject* so = SpawnObject(name, set, xform);              // 0x5B73A0, unchanged
u32 rbUid = *(u32*)(base + 0x208165C);                       // RigidBodyComponent type UID (assigned at runtime, 0xFFFFFFFF until registered)
if (so && rbUid != 0xFFFFFFFF) {
    for (SimComponent* rb = GetCompOfType(so, rbUid); rb; rb = GetCompNext(so, rbUid, 0, rb)) {
        // optional diagnostics: u32 flags = *(u32*)((u8*)rb + 0x108); void* hkBody = *(void**)((u8*)rb + 0xA8);
        SetMotionType(rb, 0x100);   // force a mode change (no-op guard in SetMotionType)
        SetMotionType(rb, 0x80);    // SIMULATED + hkpRigidBody::setMotionType(DYNAMIC, DO_ACTIVATE) + activate
        // optional: SetTransform(rb, xform); SetVelocity(rb, {0,0,-0.1f}) to nudge (SetVelocity also activates)
    }
}
// If the loop finds no component, the weapon model has no rig collision (see Unverified).
```

Pass the component pointer straight in as `RigidBody*`. `RigidBody` is the primary base at offset 0, and every game call site does the same. Call this on the game thread, right after `SpawnObject`. The Encounter code does exactly this, synchronously: spawn, look up the RigidBody, set its motion type.

## Functions (GOG RVA, first 14 bytes, signature)

| Function | GOG | First 14 bytes | Signature / notes |
|---|---|---|---|
| RigidBody::SetMotionType | 0xB15A0 | `40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF` | `void(RigidBody*, u32 mode)`. Mode is one of 0x40 FIXED, 0x80 SIMULATED, 0x100 HARD KEYFRAME, 0x200 SOFT KEYFRAME. If `(mFlags & 0x3C0) == mode` it returns at once. Otherwise it writes `mFlags`, and if `mBody` (+0xA8) exists it calls `hkpRigidBody::setMotionType` 0xD626A0 with `(1 DYNAMIC, 1 DO_ACTIVATE, 0)` for 0x80/0x200, `(4 KEYFRAMED)` for 0x100, or `(5 FIXED)` for 0x40. For dynamic it also applies the collision quality from `PhysicsObjectProperties`+0xBC and calls `hkpEntity::activate` 0xD60960. Steam 0xB1500 (+0xA0) |
| SimObject::GetComponentOfType | 0x190A60 | `44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33` | `SimComponent*(SimObject*, u32 uid)`. IsA match (`(id ^ uid) & 0xFE000000 == 0 && (~id & uid & 0x1FFFFFF) == 0`) over `[+0x68]` × `[+0x60]` |
| SimObject::GetComponentOfType (next) | 0x190AC0 | `48 89 5C 24 08 8B 59 60 45 8B D0 44 8B DA` | `SimComponent*(SimObject*, u32 uid, u32 sub=0, SimComponent* prev)`. Starts at `prev->[+0x22]+1`. The game loops over all RBs with `(so, *0x208165C, 0, prev)` |
| RigidBodyComponent type UID | global u32 0x208165C (and 0x2081658, the same value) | n/a | Written once by 0x454550 (RigidBodyComponent GetDesc). Use `*(u32*)` at runtime |
| RigidBody::SetVelocity (optional) | 0xB28F0 | `40 53 48 83 EC 30 48 8B 99 A8 00 00 00 48` | `void(RigidBody*, const qVector3&)`. `hkpEntity::activate` then `motion->setLinearVelocity`. Steam 0xB2850 (+0xA0) |
| RigidBody::SetTransform (optional) | 0xB26D0 | `40 53 48 83 EC 60 48 8B D9 48 8D 4C 24 20` | `void(RigidBody*, const qMatrix44&)`. Writes to the Havok body if it exists, otherwise to the instance data. Steam 0xB2630 (+0xA0) |
| RigidBody::IsSleeping (diagnostic) | 0xACDE0 | `48 83 EC 28 48 8B 89 A8 00 00 00 48 85 C9` | `bool(RigidBody*)`. Steam 0xACD30 (+0xB0) |

Relevant RigidBody fields, confirmed by the ctor at 0x99D00 and by SetMotionType: +0x98 `mInstanceData`, +0xA0 `mCollisionMeshData`, +0xA8 `mBody` (hkpRigidBody*), +0x108 `mFlags`. The flags are 0x1 ACTIVE_REGION_MGT, 0x2 INFLATED, 0x10 JUST_SPAWNED, 0x3C0 the motion bits, plus 0x800 (set by RigidBodyComponent ctor and Inflate) and 0x2000 (when `mDrivesBoneTransform`).

## Mechanism and evidence

### 1. Where a weapon's rigid body comes from
* The weapon property sets (`object-physical-weapon`, `-firearm`, `-smg-45cal_*`) have no RigidBody parent and no `CollisionModelName`. Real physics props have both, for example `object-physical-prop-LOW_BeerBottle001`: parent `default-component-RigidBody` and `CollisionModelName=LOW_BeerBottle001_P`.
* The `CollisionModelName` path is factory 0x470E00 (`4C 8B DC 55 56 57 48 81 EC 80 00 00 00 49`), which reads global symbol 0x23AA018 = "CollisionModelName". It is called from the component builder 0x589090. Weapons never take this path.
* Weapons have `component_CharacterAnimation`. `BaseAnimationComponent` vtable 0x17C32C8 slot 6 (OnAttach) = **0x586360** (`48 89 5C 24 08 48 89 74 24 10 57 48 83 EC`). Its tail, at 0x5865D8, calls **0x4554C0** with `(PhysicsSystem* = *(0x216B2C8), SimObject*, this->[+0x60])`. The CharacterAnimationComponent override 0x586610 and a third override 0x586850 also call 0x586360.
* 0x4554C0 (`48 8B C4 4C 89 40 18 55 56 57 41 54 41 55`) loops over `rig->[+0x98]` pairs (boneIndex, collisionMeshUid), with the count at `rig->[+0x90]`. For each pair it looks up the CollisionMeshData (0xC0AA0), skips it if `props->mStaticWorldDestructable` (+0x8C), and builds a CollisionInstanceData from the SimObject's TransformNode world matrix times the bone pose. It then allocates a RigidBodyComponent (pool 0x452230, 0x1D8 bytes) and runs the ctor **0x44D550** `(this, mesh, inst, flags = (props+0xC8 mActiveRegionManagement==0), boneIndex)`. After that it calls `rb->vfunc+0x78(true)` = RigidBodyComponent::Inflate **0x468E90** → RigidBody::Inflate **0xABB40** (`48 8B C4 57 41 56 41 57 48 81 EC 80 01 00`). That builds the hkpRigidBody, sets INFLATED, and queues the body on the PhysicsSystem add list (+0x88). Finally it attaches the component to the SimObject.
* RigidBody ctor **0x99D00** sets the starting motion from `PhysicsObjectProperties.mMotionType` (+0xC0, CollisionGeomFlags): 4 (ANIMATED) → 0x100 HARD KEYFRAME, 1 (STATIC) → 0x40 FIXED, anything else → 0x80 SIMULATED. It also ORs in 0x10 JUST_SPAWNED.
* `CreateAndAttachProp` 0x524150 relies on the same source. With `deletePhysicsFails`, it treats a prop as "physics failed" when `animComp->[+0x60]->count(+0x90) > 0` but no RigidBody component exists after the spawn. The checks are at 0x52461F–0x52463D. LotusPatch site 2 at 0x524622 is that `je`.

### 2. What the game does to a weapon it spawns for equipping
* In the Encounter unit spawn **0x3F63F0** ("EncounterWeapon"), the code at 0x3F68E6 runs `SpawnObject(name, set, prio 0, layer 0, 0, 0)` 0x5B7460, then `GetComponentOfType(RigidBody)`, then `SetMotionType(rb, 0x100)` at 0x3F6972, then `InventoryComponent::Equip(obj)` at 0x3F69EA. The Equip at 0x5271F0 is a thunk to 0x527200 with `(obj, false, 0)`; Steam 0x526F80/0x526F90.
* The same spawn-then-0x100 pattern appears at 0x4B7AB7 ("RestoredWeaponStowed"), 0x522C5F (SimObjectUtility, "WorldContextComponent.Attachment") and NIS setup 0x3E8217.
* `Creature::MakeAttachment` **0x3A09D0** (`41 54 41 56 41 57 48 83 EC 30 48 C7 44 24`; strings "Creature.AttachmentCreature" / "Creature.AttachmentRigidBody") loops over all RigidBodyComponents of the attached item and calls `SetMotionType(0x100)` (0x3A0DD0–0x3A0DF7).

### 3. What the game does when a weapon is dropped
* `InventoryComponent::UnEquip(slot, bDeleteFromWorld)` is at **0x557CA0** (`44 88 44 24 18 41 54 41 55 48 83 EC 68 4C`; Steam 0x557A40, +0x260; string "InventoryComponent::UnEquip"). It calls RemoveObjectFromInventory 0x549380, then **`Creature::RemoveAttachment` 0x3ADDD0** (`40 53 48 83 EC 20 48 8B 99 B8 00 00 00 48`) at 0x55832D with `(creature, ownerSO, boneIdx, item)`.
* RemoveAttachment finds the attachment, calls its vfunc **+0x48 (Detach)**, unlinks it and deletes it.
* `AttachmentRigidBody` vtable 0x1771C08 slot 9 = **0x3ABF20** (`48 83 EC 28 48 8B 49 68 48 85 C9 74 7D 0F`): `SetMotionType(item's RigidBody, 0x80)`.
* `AttachmentCreature` vtable 0x1771AE8 slot 9 = **0x3ABFB0**: unless the creature handles it, it loops over all of the item's RigidBodyComponents and calls `SetMotionType(0x80)` (0x3AC0B3–0x3AC0DA). A third variant at 0x3AC0F0 (vtable 0x17BD160 area) does the same at 0x3AC1FB.
* UnEquip itself applies no impulse. The drop is only the switch to simulated with activation. `bDeleteFromWorld` destroys the object instead (0x1906F0).

### 4. Spawn overloads, SceneLayer and SceneObjectProperties
None of them affect physics. The rigid body is created in `BaseAnimationComponent::OnAttach` from the model rig, whichever overload runs. The game's own weapon spawn uses 0x5B7460 with layer = 0 and finds the RigidBody right away. 0x5B7320 and 0x5B7360 only resolve the set name and then jump to 0x5B73A0 and 0x5B7460 (see GOG_MAP). No property-set flag puts physics on hold: weapons have none, and the "on hold" state is just the keyframed motion type that attach applies. Keep the current 0x5B73A0 call.

### 5. Other SetMotionType callers (context)
| Caller | Mode | Context |
|---|---|---|
| 0x3E7BE2 | 0x80 | NIS restore |
| 0x46F86D | 0x80 | RigidBodyComponent vfunc slot 14 |
| 0x46DB2A / 0x46DB55 | 0x100 when `proxyMode == 2 && motionType == 2`, otherwise 0x80 | RigidBodyComponent::NotifyProxyModeChanged 0x46DB00 (Steam 0x46D870); ePM_PROXY_REMOTE_PHYSICS = 2 |
| 0x2F1B19, 0x47E4C4, 0x4F9011, 0x4F90DD | 0x80 or 0x100 | Conditional; state-machine and multi-body code |

## Unverified
* **The weapon's starting motion type.** The asset's `PhysicsObjectProperties.mMotionType` is in the physics bundle, not in the XML, so I could not read it. "Floats" fits either ANIMATED (keyframed, 0x100) or a dynamic body that never got activated. The 0x100 → 0x80 sequence covers both. Log `*(u32*)(rb+0x108) & 0x3C0` before the change to find out which it is.
* **Whether the spawned weapon has a RigidBodyComponent at all.** It depends on the rig-collision table at `animComp+0x60` (count at +0x90) being non-empty when OnAttach runs. Expected yes, since dropped NPC weapons are physical, but this was not seen at runtime. If the lookup returns null, the weapon model has no rig collision. The fallback would be calling 0x4554C0 by hand with `(*(void**)(base+0x216B2C8), so, *(void**)(animComp+0x60))`, but that is untested and not recommended.
* **Pickup behaviour.** This is assumed to work once the weapon is physical: it keeps component_Interactable and InventoryItem, the same as a dropped weapon. Not checked.
* **Type UID values.** The RigidBodyComponent type UID at 0x208165C is assigned at runtime (static file value 0xFFFFFFFF). Read it at runtime and do not hardcode it.
* **Names for unnamed functions.** Function names without an SDK entry are inferred from strings and behaviour. 0x3A09D0, 0x3ADDD0, 0x3ABF20 and 0x3ABFB0 are recognised by RTTI vtables and strings. 0x4554C0 and 0x586360 by their call graph and vtable slot.
