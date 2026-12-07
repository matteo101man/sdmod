#pragma once
#include "mods.hh"
#include <vector>

namespace sdmod
{
    // Cut Content Restoration runtime (cut_content.cc):
    //   - Real retail English(US).pck cut voice playback + native Scaleform subtitles
    //   - 15 replayable Hitman Contracts (JOB_HITMAN_OBJECTIVE_001..015)
    //   - 10 replayable VIP Delivery Jobs (JOB_VIPDELIVERY_OBJECTIVE_001..020) + Limo Ambush
    //   - Restored Girlfriend Dates & Hangouts (Sandra, Amanda, Tiffany, Ilyana, Not Ping)
    //   - Bonus Cut Jobs (Black Pearl Harvest, Bus Driver, Repo Fong)
    //   - Cut Weapons Armory & Cut Vehicles Garage (incl. Hearse01)
    //   - 100% Native Sleeping Dogs Scaleform HUD, GPS Route, Objective Blips & Cash Rewards
    void InstallCutContent(const std::vector<Mod>& mods);
    void CutContentFrame();
}
