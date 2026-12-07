// Player vault over low cover (Incheon island props have no parkour markup, so the game's own
// vault never triggers there). See playervault.cc.
#pragma once

namespace sdmod
{
    // Once per game frame while the Incheon session is active: reads the vault input, tests the
    // obstacle and carries the player across.
    void PlayerVaultFrame();
    // Session teardown: drops any vault in progress and the cached player creature.
    void PlayerVaultReset();
    // From the engine pose pass (incheon_gait.cc HookWalkPose) for every creature: plays the
    // vault clip on the player's creature while a vault is in progress, otherwise does nothing.
    void PlayerVaultApplyPose(void* creature);
}
