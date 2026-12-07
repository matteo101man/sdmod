#pragma once
#include <stdint.h>

namespace sdmod
{
    struct InfantryWalkMotion {
        uint32_t uid;
        float position[2], forward[2], left[2];
        bool onRoute;
        bool nativeRoute;
    };
    bool IncheonInfantryWalkMotion(void* creature, InfantryWalkMotion& motion);
    void InstallIncheonWalkPose();
    void PrepareIncheonWalkPose(void* sampleActor);
    void* IncheonWalkCreature(void* actor);
    bool IncheonWalkPoseReady();
}
