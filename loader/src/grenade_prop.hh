// Visible thrown-grenade prop (InfantryAI M67): a streamed prop that flies along a ballistic
// arc from the thrower to the landing point, tumbling, then is deleted. Visual only: the
// explosion stays with the caller (infantryai.cc PendingGrenade / ExplodeGrenades).
//
// Prop PropertySet: object-physical-prop-StreamedObject-SDMOD_M67Grenade (mods/infantryai/grenade.xml,
// model Data\Mods\InfantryAI\M67 in ai.bix). Game thread only.
#pragma once

namespace sdmod
{
    // Queue a grenade flight. from/to are world positions (Z up, metres); `to` should be the
    // ground point. flightSeconds is clamped to [0.15, 6]. restSeconds (optional) keeps the
    // grenade lying at `to` after landing, e.g. for the fuse time, before it is removed.
    // Returns a handle >= 0, or -1 when the model / engine functions are not available yet or
    // 16 grenades are already live. The prop is spawned and its clock starts on the next
    // GrenadePropFrame call (call that once per frame, after the throws of the frame).
    int GrenadePropLaunch(const float from[3], const float to[3], float flightSeconds, float restSeconds = 0.f);

    // Per frame (game thread): spawns queued grenades, moves live ones along their arc with a
    // tumble, deletes the ones whose flight (+ rest) has ended. nowSeconds: any monotonic clock.
    void GrenadePropFrame(double nowSeconds);

    // Session teardown: deletes every live grenade prop and drops the model reference.
    void GrenadePropClear();
}
