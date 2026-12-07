#pragma once
#include <cstdint>

struct IDXGISwapChain;

namespace sdmod
{
    // Exact binary format for sdmod\mods\expanded_movesets\opg_ui.sdui ("SDUI" v1)
    namespace sdui
    {
        static constexpr char kMagic[4] = { 'S', 'D', 'U', 'I' };
        static constexpr uint32_t kVersion = 1;

        struct FileHeader
        {
            char     magic[4];   // "SDUI"
            uint32_t version;    // 1
            uint32_t atlasW;     // RGBA8 atlas width in pixels
            uint32_t atlasH;     // RGBA8 atlas height in pixels
            uint32_t numSprites; // Followed by SpriteEntry[numSprites], then atlasW*atlasH*4 RGBA8 bytes
        };
        static_assert(sizeof(FileHeader) == 20, "sdui::FileHeader must be 20 bytes");

        struct SpriteEntry
        {
            char     name[32];   // Null-padded ASCII sprite key
            uint16_t x, y, w, h; // Pixel rect in atlas
        };
        static_assert(sizeof(SpriteEntry) == 40, "sdui::SpriteEntry must be 40 bytes");
    }

    enum class OpgIcon : uint8_t
    {
        None = 0,
        Attack,       // PC: LMB   | Pad: X
        Heavy,        // PC: Q     | Pad: Hold X / RB
        Grapple,      // PC: F     | Pad: RT / B
        Counter,      // PC: RMB   | Pad: Y / LT
        Throw,        // PC: R     | Pad: B / Y
        Sprint,       // PC: SHIFT | Pad: A
        Carry,        // PC: G     | Pad: X (Hold)
        Interact,     // PC: E     | Pad: B
    };

    struct OpgPromptEntry
    {
        OpgIcon icon = OpgIcon::None;
        char    label[32]{};
        bool    highlight = false; // Gold/pulse glow (e.g. Parry Counter window!)
    };

    struct ExpandedMovesetsUiState
    {
        bool           visible = false;        // Show OPG combat prompts
        bool           usingGamepad = false;   // Auto-switched icon set (false = PC KBM, true = Xbox OPG)
        uint8_t        promptCount = 0;        // 0..5 contextual prompts (bottom-right floating OPG strip)
        OpgPromptEntry prompts[5]{};

        // Radial MeterMicrogame grapple clinch ring (front clinch / rear hold)
        bool    clinchActive = false;
        float   clinchProgress = 0.f;          // 0..1 grip dominance / struggle fill
        OpgIcon clinchIcon = OpgIcon::Sprint;
        char    clinchLabel[32]{};             // e.g. "FRONT CLINCH", "REAR GRAB", "STRUGGLE!"
        bool    clinchDanger = false;          // Victim overpowering Wei -> red-orange warning pulse

        // Impact hitmarker X flash (center-screen subtle fade, 0..1 alpha)
        float   hitmarkerAlpha = 0.f;
        bool    hitmarkerHeavy = false;

        // 3D-projected ground lock-on circle under locked target (RMB / LT)
        bool    lockActive = false;
        float   lockScreenX = 0.5f;            // Normalized screen X [0..1]
        float   lockScreenY = 0.5f;            // Normalized screen Y [0..1]
        float   lockHalfW   = 0.05f;           // Normalized half-width of perspective ground circle
        float   lockHalfH   = 0.025f;          // Normalized half-height of perspective ground circle
        bool    lockThreat  = false;           // Warm gold/red pulse when locked enemy is attacking
        bool    lockBehind  = false;           // Subtle highlight when behind locked enemy (Rear Grab)
        bool    combatBusy  = false;           // True during active attack/clinch/threatened-lock combat
    };

    // OPG / GTA VI bottom-right NPC Greet / Antagonize / Defuse prompt overlay
    struct NpcInteractUiSnapshot
    {
        bool  active = false;          // Show compact OPG interaction stack (when not in clinch/combat)
        bool  usingGamepad = false;    // Auto-switch keycap labels (E/Q/R vs Xbox Y/X/B)
        char  header[48]{};            // e.g. "STRANGER", "FRIENDLY", "ANNOYED", "AGITATED", "CALMED", "HOSTILE"
        int   moodLevel = 0;           // 0=Neutral, 1=Friendly, 2=Annoyed, 3=Agitated, 4=Hostile/Flee, 5=Defused
        bool  canGreet = false;
        bool  canAntagonize = false;
        bool  canDefuse = false;
        char  greetLabel[24]{};        // e.g. "GREET" / "CHAT"
        char  antagLabel[24]{};        // e.g. "ANTAGONIZE" / "PROVOKE"
        char  defuseLabel[24]{};       // e.g. "DEFUSE"
        bool  coolingDown = false;     // Dims action rows while Jason or NPC is speaking
        int   flashSlot = -1;          // -1, 0=Greet, 1=Antag, 2=Defuse
        float flashAlpha = 0.f;        // 0..1 crisp highlight pulse when pressed
    };

    void InitExpandedMovesetsUi(const char* modDir);
    void PublishExpandedMovesetsUi(const ExpandedMovesetsUiState& state);
    void SetNpcInteractUi(const NpcInteractUiSnapshot& snapshot);
    void RenderExpandedMovesetsUi(IDXGISwapChain* chain);
}
