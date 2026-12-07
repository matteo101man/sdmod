// Native SPatch 2.0.3 port for Sleeping Dogs: Definitive Edition (GOG CL492282) inside sdmod.
//
// Every GOG CL492282 RVA, prologue, global address, and original byte sequence below has been
// verified directly against SPatch 2.0.3 (SPatch.asi) and GOG sdhdship.exe.
//
// Zero hook collisions with sdmod:
//   - Does NOT independently hook IDXGISwapChain::Present, UIGfxTranslator::GetString (0xA28280),
//     or HealthComponent::ApplyHealthDamage (0x5221C0). Instead exports SpatchOnPresent,
//     SpatchTranslateString, SpatchOnDamage, and SpatchFrame for clean coordinator wiring.
//   - All byte patches verify exact expected bytes before writing, save originals, and support
//     clean live toggling where safe.
//   - All settings are persisted in sdmod\mods\spatch\mod.ini and exposed natively in Pause ->
//     Mod Manager -> SPatch QoL & Engine Fixes via modmenu.hh.
#include "spatch.hh"
#include "modmenu.hh"
#include "engine.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <d3d11.h>
#include <d3dcommon.h>
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace sdmod
{
    using namespace eng;

    namespace
    {
        // =====================================================================
        // Configuration (persisted in sdmod\mods\spatch\mod.ini)
        // =====================================================================
        struct SpatchConfig
        {
            bool enabled = true;

            // [Stability]
            bool fixFirstRunResolution        = true;
            bool remove120FpsCap              = true;
            bool fixOnlineProbeStall          = true;
            bool fixFileLoadCoreSpin          = true;
            bool fixFogSlicing                = true;
            bool fixFileTimestampUpdates      = true;
            bool fixAudioFileOpen             = true;
            bool fixLargeFileSizes            = true;
            bool fixContactListOverflow       = true;
            bool fixVramReporting             = true;
            bool fixScaleformTimerOverflow    = true;
            bool fixFrameCountedActivityTimer = true;

            // [Graphics]
            bool disableDof                    = true;
            bool disableCutsceneDof            = false;
            bool restoreOriginalFogAndNeon     = true;
            bool restoreOriginalEyeReflections = true;
            bool improveSphericalReflections   = true;
            int  sphericalReflectionWidth      = 0;     // 0 = auto desktop width, or 1280..4096
            bool fixPedestrianDensity          = true;
            bool fixHighFpsAverages            = true;

            // [TextureFiltering]
            int  anisotropicFiltering          = 16;    // -1, 4, 8, 16
            bool forceAnisotropicFiltering     = true;

            // [Tonemapping]
            bool agx                           = true;
            int  agxLook                       = 1;     // 0 = Neutral, 1 = MediumHigh
            int  agxStrength                   = 100;   // 0..100
            int  agxExposure                   = 100;   // 25..400

            // [Display]
            bool customFrameLimiter            = false;
            int  customFrameLimiterFps         = 0;     // 0 = off, or 30..1000
            bool useMaximumRefreshRate         = true;
            int  timeStepSmoothing             = 0;     // -1 = keep, 0 = off, 1 = on
            bool smaaUiLabel                   = false; // FXAA -> SMAA string override

            // [Cutscenes]
            bool fixCutsceneFps                = true;
            int  cutsceneFps                   = 0;     // 0 = dynamic, or 15..1000
            bool fixCutsceneZeroDt             = true;
            bool fixCutsceneSceneTime          = true;

            // [Input]
            bool forceRawMouseInput            = true;
            bool disableCameraSmoothing        = true;
            int  leftStickDeadzone             = -1;    // -1 = stock, 0..95
            int  rightStickDeadzone            = -1;    // -1 = stock, 0..95
            bool speedRumble                   = true;
            int  speedRumbleStartKmh           = 70;
            int  speedRumbleFullKmh            = 150;
            int  speedRumbleStrengthPercent    = 1;     // 0..100

            // [Gameplay]
            bool disableDrivebySlowMo          = false;
            bool disableStuntSlowMo            = false;
            bool gtaViTimeClock                = true;
            int  gtaViTimeClockDayMinutes      = 144;   // 1..1440
            bool hideCopRadarIcons             = false;
            bool dynamicRadar                  = false;
        };

        static SpatchConfig gCfg;
        static char gIniPath[MAX_PATH]{};
        static bool gSpatchInstalled = false;

        static int ClampInt(int v, int lo, int hi)
        {
            return (std::max)(lo, (std::min)(hi, v));
        }

        // =====================================================================
        // Verified GOG CL492282 Engine Functions & Globals
        // =====================================================================
        static constexpr Func kFogSlicingSet = {
            "FogSlicing::SetInterval", 0, 0x06BD70,
            "89 91 10 01 00 00 44 8D 04 D5 00 00 00 00"
        };
        static constexpr Func kActivityTimerUpdate = {
            "ActivityTimer::Update", 0, 0x3DDF90,
            "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57"
        };
        static constexpr Func kDofParameters = {
            "DOF::SetParameters", 0, 0x009360,
            "8B 02 89 41 0C 8B 42 04 89 41 10 8B 42 08"
        };
        static constexpr Func kVolumetricFogSetter = {
            "DEVolumetricFog::Apply", 0, 0x4EF500,
            "48 8B 41 60 48 8B 08 48 8B 41 08 F3 0F 10 40 20"
        };
        static constexpr Func kMaterialOnLoad = {
            "Illusion::Material::OnLoad", 0, 0x093890,
            "48 89 4C 24 08 55 56 57 41 56 41 57 48 83 EC 30"
        };
        static constexpr Func kAnisoWriter = {
            "Render::SetAnisotropyExponent", 0, 0xA21DD0,
            "48 83 EC 28 85 C9 74 09 B8 01 00 00 00 D3 E0"
        };
        static constexpr Func kSamplerBuilder = {
            "Render::BuildD3D11SamplerDesc", 0, 0xA195B0,
            "48 89 5C 24 08 57 48 83 EC 60 48 8D BA C0 00 00"
        };
        static constexpr Func kPedSpawnUpdate = {
            "PedSpawnManager::Update", 0, 0x418400,
            "40 57 48 83 EC 30 C7 41 20 01 00 00 00"
        };
        static constexpr Func kPedThrottle = {
            "PedSpawnManager::FrameRateThrottle", 0, 0x40BBB0,
            "8B 05 56 F3 C6 01 F3 0F 10 15 4A F7 C6 01"
        };
        static constexpr Func kHighFpsAverages = {
            "AverageWindow::Initialize", 0, 0x17D040,
            "40 53 48 83 EC 50 0F 29 74 24 40 48 8B D9"
        };
        static constexpr Func kPresentBuffer = {
            "Render::PresentBuffer", 0, 0x053D40,
            "40 55 56 57 48 81 EC 60 0F 00 00 48 C7 44 24 50"
        };
        static constexpr Func kNisSetPlayTime = {
            "NISInstance::SetPlayTime", 0, 0x3E50C0,
            "48 8B C4 53 55 56 57 41 54 41 55 41 56 41 57"
        };
        static constexpr Func kNisOwnerUpdate = {
            "NISInstance::Update", 0, 0x3E6BF0,
            "48 8B C4 48 89 58 18 55 56 57 48 81 EC D0 00 00"
        };
        static constexpr Func kFrameFlowUpdate = {
            "Game::FrameFlowUpdate", 0, 0x590D30,
            "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57"
        };
        static constexpr Func kCutsceneFlowOwner = {
            "NISManager::Update", 0, 0x412490,
            "40 53 48 83 EC 60 0F 29 7C 24 40 48 8B D9"
        };
        static constexpr Func kTimeDilateApply = {
            "TimeDilate::Apply", 0, 0x300F80,
            "40 53 48 83 EC 50 48 C7 44 24 30 FE FF FF FF"
        };
        static constexpr Func kTimeOfDayClockUpdate = {
            "TimeOfDayManager::UpdateClock", 0, 0x06BFD0,
            "48 8B C4 48 89 58 08 48 89 78 18 55 48 8D 68 A1"
        };
        static constexpr Func kRadarUpdate = {
            "UIHKMinimapWidget::Update", 0, 0x5E5970,
            "48 8B C4 55 48 8B EC 48 81 EC 80 00 00 00"
        };
        static constexpr Func kRadarSetVisible = {
            "UIHKMinimapWidget::SetVisible", 0, 0x5E1BE0,
            "4C 8B DC 57 48 83 EC 60 49 C7 43 B8 FE FF FF FF"
        };
        static constexpr Func kIsUiPaused = {
            "UIScreenManager::IsPaused", 0, 0x5EE350,
            "40 57 48 83 EC 20 48 8D 0D A3 EB DF 01"
        };
        static constexpr Func kIsCharacterInVehicle = {
            "Character::IsInVehicle", 0, 0x539CC0,
            "48 83 EC 28 48 85 C9 75 07 32 C0 48 83 C4 28 C3"
        };

        // Verified GOG CL492282 Engine Globals
        static constexpr uint32_t kRvaInCutsceneDof      = 0x2136362; // uint8_t
        static constexpr uint32_t kRvaFogNeonIntensity   = 0x2163804; // float
        static constexpr uint32_t kRvaAnisotropyValue    = 0x20F2A0C; // uint32_t
        static constexpr uint32_t kRvaTimeScaleFloat     = 0x203C958; // float
        static constexpr uint32_t kRvaTimeScaleActive    = 0x203C95C; // uint8_t
        static constexpr uint32_t kRvaSimTimeScale       = 0x203C970; // float
        static constexpr uint32_t kRvaRadarVisibleBool   = 0x208E6C0; // uint8_t
        static constexpr uint32_t kRvaHudSingletonPtr    = 0x2430CC8; // void*
        static constexpr uint32_t kRvaCameraModeUint     = 0x2432F00; // uint32_t (2 = vehicle)
        static constexpr uint32_t kRvaD3D11DevicePtr     = 0x2439AE8; // ID3D11Device*
        static constexpr uint32_t kRvaCurAdapterPtr      = 0x2439AF8; // IDXGIAdapter*
        static constexpr uint32_t kRvaVram32             = 0x2439BB0; // uint32_t
        static constexpr uint32_t kRvaAdapterCount       = 0x243A3A0; // uint32_t
        static constexpr uint32_t kRvaAdapterListPtr     = 0x243A3A8; // void*

        // =====================================================================
        // Safe Reversible Byte-Patch Helper
        // =====================================================================
        struct ReversiblePatch
        {
            const char* name = nullptr;
            uintptr_t   addr = 0;
            std::vector<uint8_t> orig;
            std::vector<uint8_t> patched;
            bool verified = false;
            bool applied  = false;

            bool InitAtRva(const char* patchName, uint32_t rva,
                           const uint8_t* expectedOrig, const uint8_t* newBytes, size_t len)
            {
                name = patchName;
                addr = Base() + rva;
                orig.assign(expectedOrig, expectedOrig + len);
                patched.assign(newBytes, newBytes + len);
                verified = (std::memcmp(reinterpret_cast<const void*>(addr), expectedOrig, len) == 0);
                if (!verified) {
                    Log("spatch: byte-check FAILED for %s at +0x%X", patchName, rva);
                }
                return verified;
            }

            bool InitAtAddr(const char* patchName, uintptr_t targetAddr,
                            const uint8_t* expectedOrig, const uint8_t* newBytes, size_t len)
            {
                name = patchName;
                addr = targetAddr;
                orig.assign(expectedOrig, expectedOrig + len);
                patched.assign(newBytes, newBytes + len);
                verified = (addr != 0 && std::memcmp(reinterpret_cast<const void*>(addr), expectedOrig, len) == 0);
                if (!verified) {
                    Log("spatch: byte-check FAILED for %s at 0x%llX",
                        patchName, static_cast<unsigned long long>(targetAddr));
                }
                return verified;
            }

            bool SetEnabled(bool enable)
            {
                if (!verified || !addr || orig.empty()) return false;
                if (applied == enable) return true;
                const std::vector<uint8_t>& want = enable ? patched : orig;
                DWORD oldProt = 0;
                if (!VirtualProtect(reinterpret_cast<void*>(addr), want.size(), PAGE_EXECUTE_READWRITE, &oldProt)) {
                    Log("spatch: VirtualProtect FAILED for %s", name);
                    return false;
                }
                std::memcpy(reinterpret_cast<void*>(addr), want.data(), want.size());
                DWORD tmp = 0;
                VirtualProtect(reinterpret_cast<void*>(addr), want.size(), oldProt, &tmp);
                FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(addr), want.size());
                applied = enable;
                return true;
            }

            bool UpdatePatchedBytes(const uint8_t* newBytes, size_t len, bool enableNow)
            {
                if (!verified || len != orig.size()) return false;
                patched.assign(newBytes, newBytes + len);
                if (enableNow) {
                    applied = false; // force rewrite with new payload
                    return SetEnabled(true);
                }
                return SetEnabled(false);
            }
        };

        // Verified PE section AOB scan (fallback if direct GOG RVA doesn't match)
        static uintptr_t FindUniqueAobInModule(const uint8_t* pattern, size_t len)
        {
            const uintptr_t base = Base();
            if (!base || !pattern || !len) return 0;
            auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
            auto* sec = IMAGE_FIRST_SECTION(nt);
            uintptr_t found = 0;
            int matches = 0;
            for (WORD s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
                const uint8_t* start = reinterpret_cast<const uint8_t*>(base + sec[s].VirtualAddress);
                const size_t size = sec[s].Misc.VirtualSize;
                if (size < len) continue;
                for (size_t i = 0; i + len <= size; ++i) {
                    if (start[i] == pattern[0] && std::memcmp(start + i, pattern, len) == 0) {
                        found = reinterpret_cast<uintptr_t>(start + i);
                        if (++matches > 1) return 0; // must be unique!
                    }
                }
            }
            return matches == 1 ? found : 0;
        }

        static bool CheckBytesAtRva(uint32_t rva, const uint8_t* expected, size_t len)
        {
            return std::memcmp(reinterpret_cast<const void*>(Base() + rva), expected, len) == 0;
        }

        // Near-relay executable page allocator within +/- 2 GB of Base() for 32-bit rel calls
        static void* AllocNearBase(size_t size)
        {
            const uintptr_t base = Base();
            SYSTEM_INFO si{};
            GetSystemInfo(&si);
            const uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;

            // Search upward from base + 64MB up to +1.8GB, then downward
            for (int dir = 0; dir < 2; ++dir) {
                for (uintptr_t off = 0x04000000ULL; off < 0x70000000ULL; off += gran * 16) {
                    uintptr_t cand = (dir == 0) ? (base + off) : (base > off ? base - off : 0);
                    if (cand < 0x10000000ULL) continue;
                    cand &= ~(gran - 1);
                    void* p = VirtualAlloc(reinterpret_cast<void*>(cand), size,
                                           MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                    if (p) {
                        intptr_t diff = reinterpret_cast<intptr_t>(p) - static_cast<intptr_t>(base);
                        if (diff > -0x7F000000LL && diff < 0x7F000000LL) return p;
                        VirtualFree(p, 0, MEM_RELEASE);
                    }
                }
            }
            return nullptr;
        }

        // =====================================================================
        // Managed Byte Patch Instances
        // =====================================================================
        static ReversiblePatch gPatchFirstRunRes;
        static ReversiblePatch gPatchRemove120Cap;
        static ReversiblePatch gPatchOnlineProbe;
        static ReversiblePatch gPatchFileSpinArg;
        static ReversiblePatch gPatchFileSpinBackedge;
        static ReversiblePatch gPatchFileTimestamp;
        static ReversiblePatch gPatchAudioHandleTest;
        static ReversiblePatch gPatchAudioHandleMov;
        static ReversiblePatch gPatchLargeFileSize;
        static ReversiblePatch gPatchContactList;
        static ReversiblePatch gPatchScaleformQpc;
        static ReversiblePatch gPatchVramCap64;
        static ReversiblePatch gPatchForceAniso;
        static ReversiblePatch gPatchSphericalRefl;
        static ReversiblePatch gPatchRawMouse;
        static ReversiblePatch gPatchCamSmooth;
        static ReversiblePatch gPatchDeadzones;
        static ReversiblePatch gPatchCopSym[4];

        static void* gVramStubPage = nullptr;
        static bool  gBootSphericalApplied = false;

        // Helper: detect current display resolution width for SphericalReflectionWidth=0
        static int DetectDisplayWidth()
        {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth >= 1280) {
                return static_cast<int>(dm.dmPelsWidth);
            }
            const int smW = GetSystemMetrics(SM_CXSCREEN);
            return smW >= 1280 ? smW : 1920;
        }

        static void InitAllBytePatches()
        {
            // 1. FixFirstRunResolution (0x1788250: "1920x1880" -> "1920x1080")
            {
                static const uint8_t orig[9]  = { '1','9','2','0','x','1','8','8','0' };
                static const uint8_t patch[9] = { '1','9','2','0','x','1','0','8','0' };
                gPatchFirstRunRes.InitAtRva("FixFirstRunResolution", 0x1788250, orig, patch, 9);
            }

            // 2. Remove120FPSCap (0x6A0FC0 verified + 0x6A13C1: jne +0x86 -> jmp +0x87; nop)
            {
                static const uint8_t fnPrologue[11] = { 0x40,0x53,0x55,0x56,0x57,0x41,0x56,0x48,0x83,0xEC,0x60 };
                static const uint8_t orig[6]  = { 0x0F, 0x85, 0x86, 0x00, 0x00, 0x00 };
                static const uint8_t patch[6] = { 0xE9, 0x87, 0x00, 0x00, 0x00, 0x90 };
                if (CheckBytesAtRva(0x6A0FC0, fnPrologue, sizeof(fnPrologue))) {
                    gPatchRemove120Cap.InitAtRva("Remove120FPSCap", 0x6A13C1, orig, patch, 6);
                } else {
                    Log("spatch: Remove120FPSCap prologue mismatch at +0x6A0FC0");
                }
            }

            // 3. FixOnlineProbeStall (0xA36FC5: call [InternetOpenUrlA] -> xor rax,rax; nop; nop; nop)
            {
                static const uint8_t orig[6]  = { 0xFF, 0x15, 0x65, 0x49, 0xBF, 0x00 };
                static const uint8_t patch[6] = { 0x48, 0x31, 0xC0, 0x90, 0x90, 0x90 };
                gPatchOnlineProbe.InitAtRva("FixOnlineProbeStall", 0xA36FC5, orig, patch, 6);
            }

            // 4. FixFileLoadCoreSpin (0x18CB1B verified; 0x18CB26 xor ecx,ecx -> xchg eax,ecx; nop; 0x18CB36 je -0x12 -> je -0x10)
            {
                static const uint8_t hdr[11] = { 0x8B,0x81,0x88,0x00,0x00,0x00,0x83,0xF8,0x01,0x75,0x12 };
                static const uint8_t o1[2] = { 0x33, 0xC9 };
                static const uint8_t p1[2] = { 0x91, 0x90 };
                static const uint8_t o2[2] = { 0x74, 0xEE };
                static const uint8_t p2[2] = { 0x74, 0xF0 };
                if (CheckBytesAtRva(0x18CB1B, hdr, sizeof(hdr))) {
                    gPatchFileSpinArg.InitAtRva("FixFileLoadCoreSpin_arg", 0x18CB26, o1, p1, 2);
                    gPatchFileSpinBackedge.InitAtRva("FixFileLoadCoreSpin_backedge", 0x18CB36, o2, p2, 2);
                } else {
                    Log("spatch: FixFileLoadCoreSpin header mismatch at +0x18CB1B");
                }
            }

            // 5. FixFileTimestampUpdates (0xA3932A: OPEN_EXISTING(3) -> OPEN_ALWAYS(4))
            {
                static const uint8_t orig[8]  = { 0xC7,0x44,0x24,0x20, 0x03,0x00,0x00,0x00 };
                static const uint8_t patch[8] = { 0xC7,0x44,0x24,0x20, 0x04,0x00,0x00,0x00 };
                gPatchFileTimestamp.InitAtRva("FixFileTimestampUpdates", 0xA3932A, orig, patch, 8);
            }

            // 6. FixAudioFileOpen (0xA34ABB: test rax,rax -> inc rax; 0xA34AD7: mov rcx,rax -> mov rcx,rbx)
            {
                static const uint8_t o1[3] = { 0x48, 0x85, 0xC0 };
                static const uint8_t p1[3] = { 0x48, 0xFF, 0xC0 };
                static const uint8_t o2[3] = { 0x48, 0x8B, 0xC8 };
                static const uint8_t p2[3] = { 0x48, 0x8B, 0xCB };
                gPatchAudioHandleTest.InitAtRva("FixAudioFileOpen_test", 0xA34ABB, o1, p1, 3);
                gPatchAudioHandleMov.InitAtRva("FixAudioFileOpen_mov", 0xA34AD7, o2, p2, 3);
            }

            // 7. FixLargeFileSizes (0x128DCBB: 64-bit FileSizeHigh:FileSizeLow composition)
            {
                static const uint8_t orig[14]  = { 0x8B,0x55,0x08,0x03,0x55,0x0C,0x49,0x8B,0xCE,0xE8,0x77,0xDB,0xFF,0xFF };
                static const uint8_t patch[14] = { 0x48,0x8B,0x55,0x08,0x48,0xC1,0xCA,0x20,0x49,0x89,0x56,0x08,0x66,0x90 };
                gPatchLargeFileSize.InitAtRva("FixLargeFileSizes", 0x128DCBB, orig, patch, 14);
            }

            // 8. FixContactListOverflow (0x5D1C46: 5-byte call -> 5x NOP)
            {
                static const uint8_t orig[5]  = { 0xE8, 0xD1, 0xEB, 0xCD, 0x00 };
                static const uint8_t patch[5] = { 0x90, 0x90, 0x90, 0x90, 0x90 };
                gPatchContactList.InitAtRva("FixContactListOverflow", 0x5D1C46, orig, patch, 5);
            }

            // 9. FixScaleformTimerOverflow (0x98AFE4: 128-bit mul/div avoids 64-bit QPC*1e6 wrap)
            {
                static const uint8_t orig[15]  = { 0x48,0x69,0xDB,0x40,0x42,0x0F,0x00,0x33,0xD2,0x48,0x8B,0xC3,0x49,0xF7,0xF0 };
                static const uint8_t patch[15] = { 0x48,0x8B,0xC3,0xB9,0x40,0x42,0x0F,0x00,0x48,0xF7,0xE1,0x49,0xF7,0xF0,0x90 };
                gPatchScaleformQpc.InitAtRva("FixScaleformTimerOverflow", 0x98AFE4, orig, patch, 15);
            }

            // 10. FixVRAMReporting (0xA4159E: 9-byte call to register-preserving 64-bit VRAM query stub)
            {
                static const uint8_t orig[9] = { 0x8B,0x05,0x0C,0x86,0x9F,0x01,0xC1,0xE8,0x14 };
                if (CheckBytesAtRva(0xA4159E, orig, 9)) {
                    gVramStubPage = AllocNearBase(0x1000);
                    if (gVramStubPage) {
                        uint8_t stub[0x64]{};
                        const uintptr_t base = Base();
                        const uint64_t addrList  = base + kRvaAdapterListPtr;
                        const uint64_t addrCount = base + kRvaAdapterCount;
                        const uint64_t addrCur   = base + kRvaCurAdapterPtr;
                        const uint64_t addrVram  = base + kRvaVram32;

                        // Exact SPatch 2.0.3 register-preserving 64-bit VRAM query stub (only clobbers RAX & flags)
                        stub[0x00] = 0x51; // push rcx
                        stub[0x01] = 0x52; // push rdx
                        stub[0x02] = 0x48; stub[0x03] = 0xB8;
                        std::memcpy(stub + 0x04, &addrList, 8);
                        stub[0x0C] = 0x48; stub[0x0D] = 0x8B; stub[0x0E] = 0x00; // mov rax, [rax]
                        stub[0x0F] = 0x48; stub[0x10] = 0xBA;
                        std::memcpy(stub + 0x11, &addrCount, 8);
                        stub[0x19] = 0x8B; stub[0x1A] = 0x12;                    // mov edx, [rdx]
                        stub[0x1B] = 0x48; stub[0x1C] = 0xB9;
                        std::memcpy(stub + 0x1D, &addrCur, 8);
                        stub[0x25] = 0x48; stub[0x26] = 0x8B; stub[0x27] = 0x09; // mov rcx, [rcx]
                        stub[0x28] = 0x48; stub[0x29] = 0x85; stub[0x2A] = 0xC0; // test rax, rax
                        stub[0x2B] = 0x74; stub[0x2C] = 0x17;                    // je fallback (0x44)
                        stub[0x2D] = 0x85; stub[0x2E] = 0xD2;                    // test edx, edx
                        stub[0x2F] = 0x74; stub[0x30] = 0x13;                    // je fallback (0x44)
                        // loop (0x31):
                        stub[0x31] = 0x48; stub[0x32] = 0x39; stub[0x33] = 0x88; // cmp [rax+0x138], rcx
                        stub[0x34] = 0x38; stub[0x35] = 0x01; stub[0x36] = 0x00; stub[0x37] = 0x00;
                        stub[0x38] = 0x74; stub[0x39] = 0x1C;                    // je found (0x56)
                        stub[0x3A] = 0x48; stub[0x3B] = 0x05;                    // add rax, 0x150
                        stub[0x3C] = 0x50; stub[0x3D] = 0x01; stub[0x3E] = 0x00; stub[0x3F] = 0x00;
                        stub[0x40] = 0xFF; stub[0x41] = 0xCA;                    // dec edx
                        stub[0x42] = 0x75; stub[0x43] = 0xED;                    // jne loop (0x31)
                        // fallback (0x44):
                        stub[0x44] = 0x48; stub[0x45] = 0xB8;
                        std::memcpy(stub + 0x46, &addrVram, 8);
                        stub[0x4E] = 0x8B; stub[0x4F] = 0x00;                    // mov eax, [rax]
                        stub[0x50] = 0xC1; stub[0x51] = 0xE8; stub[0x52] = 0x14; // shr eax, 20
                        stub[0x53] = 0x5A; stub[0x54] = 0x59; stub[0x55] = 0xC3; // pop rdx; pop rcx; ret
                        // found (0x56):
                        stub[0x56] = 0x48; stub[0x57] = 0x8B; stub[0x58] = 0x80; // mov rax, [rax+0x110]
                        stub[0x59] = 0x10; stub[0x5A] = 0x01; stub[0x5B] = 0x00; stub[0x5C] = 0x00;
                        stub[0x5D] = 0x48; stub[0x5E] = 0xC1; stub[0x5F] = 0xE8; stub[0x60] = 0x14; // shr rax, 20
                        stub[0x61] = 0x5A; stub[0x62] = 0x59; stub[0x63] = 0xC3; // pop rdx; pop rcx; ret

                        std::memcpy(gVramStubPage, stub, sizeof(stub));
                        DWORD oldP = 0;
                        VirtualProtect(gVramStubPage, 0x1000, PAGE_EXECUTE_READ, &oldP);
                        FlushInstructionCache(GetCurrentProcess(), gVramStubPage, sizeof(stub));

                        const uintptr_t site = base + 0xA4159E;
                        const intptr_t rel = reinterpret_cast<intptr_t>(gVramStubPage) - static_cast<intptr_t>(site + 5);
                        if (rel >= INT32_MIN && rel <= INT32_MAX) {
                            uint8_t callPatch[9] = { 0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90 };
                            const int32_t rel32 = static_cast<int32_t>(rel);
                            std::memcpy(callPatch + 1, &rel32, 4);
                            gPatchVramCap64.InitAtRva("FixVRAMReporting", 0xA4159E, orig, callPatch, 9);
                        }
                    }
                }
            }

            // 11. ForceAnisotropicFiltering (0xA19658: mov eax, 0x15 -> mov eax, 0x55)
            {
                static const uint8_t fnHdr[10] = { 0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x60 };
                static const uint8_t orig[5]  = { 0xB8, 0x15, 0x00, 0x00, 0x00 };
                static const uint8_t patch[5] = { 0xB8, 0x55, 0x00, 0x00, 0x00 };
                if (CheckBytesAtRva(0xA195B0, fnHdr, sizeof(fnHdr))) {
                    gPatchForceAniso.InitAtRva("ForceAnisotropicFiltering", 0xA19658, orig, patch, 5);
                }
            }

            // 12. ImproveSphericalReflections (0x04458F: 1280x640 -> configured/desktop W x W/2)
            {
                static const uint8_t orig[14] = {
                    0xC7,0x45,0xA8, 0x00,0x05,0x00,0x00,
                    0xC7,0x45,0xAC, 0x80,0x02,0x00,0x00
                };
                gPatchSphericalRefl.InitAtRva("ImproveSphericalReflections", 0x04458F, orig, orig, 14);
            }

            // 13. ForceRawMouseInput (GOG 0x494D6C + unique AOB fallback)
            {
                static const uint8_t orig[14] = {
                    0x48,0x8B,0x87,0x10,0x18,0x00,0x00,
                    0x0F,0xB6,0x88,0xBE,0x02,0x00,0x00
                };
                static const uint8_t patch[14] = {
                    0x48,0x8B,0x87,0x10,0x18,0x00,0x00,
                    0xB9,0x01,0x00,0x00,0x00,0x90,0x90
                };
                uintptr_t addr = CheckBytesAtRva(0x494D6C, orig, 14)
                    ? (Base() + 0x494D6C)
                    : FindUniqueAobInModule(orig, 14);
                if (addr) gPatchRawMouse.InitAtAddr("ForceRawMouseInput", addr, orig, patch, 14);
                else Log("spatch: ForceRawMouseInput AOB not found");
            }

            // 14. DisableCameraSmoothing (GOG 0x20729C8 + unique AOB fallback)
            {
                static const uint8_t orig[48] = {
                    0x0A,0xD7,0x23,0x3D, 0x0A,0xD7,0xA3,0x3D, 0x0A,0xD7,0x23,0x3D, 0x0A,0xD7,0xA3,0x3D,
                    0x00,0x00,0x20,0x41, 0x00,0x00,0x20,0x41, 0x00,0x00,0x48,0x42, 0x00,0x00,0x48,0x42,
                    0x9A,0x99,0x99,0x3E, 0x8F,0xC2,0x75,0x3D, 0x00,0x00,0x80,0x40, 0x66,0x66,0x66,0x3F
                };
                uint8_t patch[48];
                std::memcpy(patch, orig, 48);
                const uint32_t kHugeRate = 0x4E6E6B28u; // 1e9f
                std::memcpy(patch + 16, &kHugeRate, 4);
                std::memcpy(patch + 20, &kHugeRate, 4);
                uintptr_t addr = CheckBytesAtRva(0x20729C8, orig, 48)
                    ? (Base() + 0x20729C8)
                    : FindUniqueAobInModule(orig, 48);
                if (addr) gPatchCamSmooth.InitAtAddr("DisableCameraSmoothing", addr, orig, patch, 48);
                else Log("spatch: DisableCameraSmoothing AOB not found");
            }

            // 15. LeftStickDeadzone / RightStickDeadzone (GOG 0x1A1CE08 + unique AOB fallback)
            {
                static const uint8_t orig[52] = {
                    0xFF,0xFF,0xF9,0x3C, 0x5C,0x8F,0x42,0x3E, 0x5C,0xEC,0xAC,0x3E, 0xF5,0x6D,0xBF,0x3E,
                    0x6E,0xDB,0xB6,0x3F, 0x1D,0x47,0xC1,0x3F, 0x80,0x6F,0xCC,0x3F, 0xCA,0x6B,0xA8,0x40,
                    0x00,0x00,0x00,0xB8, 0xFF,0xFF,0xF9,0xBC, 0x5C,0x8F,0x42,0xBE, 0x5C,0x8F,0xC2,0xBE,
                    0xCA,0x6B,0xA8,0xC0
                };
                uintptr_t addr = CheckBytesAtRva(0x1A1CE08, orig, 52)
                    ? (Base() + 0x1A1CE08)
                    : FindUniqueAobInModule(orig, 52);
                if (addr) gPatchDeadzones.InitAtAddr("ControllerDeadzones", addr, orig, orig, 52);
                else Log("spatch: ControllerDeadzones AOB not found");
            }

            // 16. HideCopRadarIcons (4 verified GOG .rdata cop symbol strings)
            {
                struct CopSym { uint32_t rva; const char* text; };
                static constexpr CopSym kCopSyms[4] = {
                    { 0x17BEC68, "cop_foot_patrol_symbol" },
                    { 0x17BEC80, "cop_vehicle_patrol_symbol" },
                    { 0x17BECA0, "cop_foot_symbol" },
                    { 0x17BECB0, "cop_symbol" },
                };
                for (int i = 0; i < 4; ++i) {
                    const size_t fullLen = std::strlen(kCopSyms[i].text) + 1;
                    if (CheckBytesAtRva(kCopSyms[i].rva,
                            reinterpret_cast<const uint8_t*>(kCopSyms[i].text), fullLen)) {
                        const uint8_t origC = static_cast<uint8_t>(kCopSyms[i].text[0]);
                        const uint8_t nulC  = 0;
                        gPatchCopSym[i].InitAtRva(kCopSyms[i].text, kCopSyms[i].rva, &origC, &nulC, 1);
                    }
                }
            }
        }

        static void SyncDeadzonePatch()
        {
            if (!gPatchDeadzones.verified) return;
            const bool active = gCfg.enabled && (gCfg.leftStickDeadzone >= 0 || gCfg.rightStickDeadzone >= 0);
            if (!active) {
                gPatchDeadzones.SetEnabled(false);
                return;
            }
            uint8_t buf[52];
            std::memcpy(buf, gPatchDeadzones.orig.data(), 52);
            if (gCfg.leftStickDeadzone >= 0) {
                const float dz = ClampInt(gCfg.leftStickDeadzone, 0, 95) / 100.0f;
                const float inv = 1.0f / (1.0f - dz);
                std::memcpy(buf + 8,  &dz,  4);
                std::memcpy(buf + 20, &inv, 4);
            }
            if (gCfg.rightStickDeadzone >= 0) {
                const float dz = ClampInt(gCfg.rightStickDeadzone, 0, 95) / 100.0f;
                const float inv = 1.0f / (1.0f - dz);
                std::memcpy(buf + 12, &dz,  4);
                std::memcpy(buf + 24, &inv, 4);
            }
            gPatchDeadzones.UpdatePatchedBytes(buf, 52, true);
        }

        static void SyncSphericalPatch()
        {
            if (!gPatchSphericalRefl.verified) return;
            const bool active = gCfg.enabled && gCfg.improveSphericalReflections;
            if (!active) {
                gPatchSphericalRefl.SetEnabled(false);
                return;
            }
            int w = gCfg.sphericalReflectionWidth > 0 ? gCfg.sphericalReflectionWidth : DetectDisplayWidth();
            w = ClampInt(w, 1280, 4096);
            if (w & 1) --w;
            const uint32_t uw = static_cast<uint32_t>(w);
            const uint32_t uh = uw / 2;
            uint8_t buf[14];
            std::memcpy(buf, gPatchSphericalRefl.orig.data(), 14);
            std::memcpy(buf + 3,  &uw, 4);
            std::memcpy(buf + 10, &uh, 4);
            gPatchSphericalRefl.UpdatePatchedBytes(buf, 14, true);
            if (!gBootSphericalApplied) {
                gBootSphericalApplied = true;
                Log("spatch: spherical reflections patched to %ux%u", uw, uh);
            }
        }

        static void SyncAllBytePatches()
        {
            const bool on = gCfg.enabled;
            gPatchFirstRunRes.SetEnabled(on && gCfg.fixFirstRunResolution);
            gPatchRemove120Cap.SetEnabled(on && gCfg.remove120FpsCap);
            gPatchOnlineProbe.SetEnabled(on && gCfg.fixOnlineProbeStall);
            const bool spinOn = on && gCfg.fixFileLoadCoreSpin &&
                                gPatchFileSpinArg.verified && gPatchFileSpinBackedge.verified;
            gPatchFileSpinArg.SetEnabled(spinOn);
            gPatchFileSpinBackedge.SetEnabled(spinOn);
            gPatchFileTimestamp.SetEnabled(on && gCfg.fixFileTimestampUpdates);
            const bool audioOn = on && gCfg.fixAudioFileOpen &&
                                 gPatchAudioHandleTest.verified && gPatchAudioHandleMov.verified;
            gPatchAudioHandleTest.SetEnabled(audioOn);
            gPatchAudioHandleMov.SetEnabled(audioOn);
            gPatchLargeFileSize.SetEnabled(on && gCfg.fixLargeFileSizes);
            gPatchContactList.SetEnabled(on && gCfg.fixContactListOverflow);
            gPatchScaleformQpc.SetEnabled(on && gCfg.fixScaleformTimerOverflow);
            gPatchVramCap64.SetEnabled(on && gCfg.fixVramReporting);
            gPatchForceAniso.SetEnabled(on && gCfg.forceAnisotropicFiltering);
            SyncSphericalPatch();
            gPatchRawMouse.SetEnabled(on && gCfg.forceRawMouseInput);
            gPatchCamSmooth.SetEnabled(on && gCfg.disableCameraSmoothing);
            SyncDeadzonePatch();
            for (int i = 0; i < 4; ++i) {
                gPatchCopSym[i].SetEnabled(on && gCfg.hideCopRadarIcons);
            }
        }

        // =====================================================================
        // DisplaySettings.xml Updater (UseMaximumRefreshRate & TimeStepSmoothing)
        // =====================================================================
        static bool ReadXmlIntTag(const std::string& xml, const char* tag, int& outVal)
        {
            const std::string open = std::string("<") + tag + ">";
            const std::string close = std::string("</") + tag + ">";
            const size_t a = xml.find(open);
            if (a == std::string::npos) return false;
            const size_t b = xml.find(close, a + open.size());
            if (b == std::string::npos) return false;
            const std::string inner = xml.substr(a + open.size(), b - (a + open.size()));
            try {
                outVal = std::stoi(inner);
                return true;
            } catch (...) {
                return false;
            }
        }

        static bool SetXmlIntTag(std::string& xml, const char* tag, int val, bool& changed)
        {
            const std::string open = std::string("<") + tag + ">";
            const std::string close = std::string("</") + tag + ">";
            const std::string valStr = std::to_string(val);
            const size_t a = xml.find(open);
            if (a != std::string::npos) {
                const size_t b = xml.find(close, a + open.size());
                if (b == std::string::npos) return false;
                const std::string cur = xml.substr(a + open.size(), b - (a + open.size()));
                if (cur != valStr) {
                    xml.replace(a + open.size(), b - (a + open.size()), valStr);
                    changed = true;
                }
                return true;
            }
            const size_t endRoot = xml.rfind("</DisplaySettings>");
            if (endRoot == std::string::npos) return false;
            const std::string line = "\t" + open + valStr + close + "\n";
            xml.insert(endRoot, line);
            changed = true;
            return true;
        }

        static int FindMaxRefreshRateHz(int width, int height)
        {
            int bestHz = 0;
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); ++i) {
                if (width > 0 && height > 0) {
                    if (static_cast<int>(dm.dmPelsWidth) != width || static_cast<int>(dm.dmPelsHeight) != height)
                        continue;
                }
                if (static_cast<int>(dm.dmDisplayFrequency) > bestHz) {
                    bestHz = static_cast<int>(dm.dmDisplayFrequency);
                }
            }
            if (bestHz <= 0) {
                if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) {
                    bestHz = static_cast<int>(dm.dmDisplayFrequency);
                }
            }
            return bestHz;
        }

        static void UpdateDisplaySettingsFile(const char* relPath)
        {
            if (!gCfg.enabled) return;
            if (!gCfg.useMaximumRefreshRate && gCfg.timeStepSmoothing < 0) return;

            std::ifstream in(relPath, std::ios::binary);
            if (!in) return;
            std::stringstream ss;
            ss << in.rdbuf();
            in.close();
            std::string xml = ss.str();
            if (xml.find("<DisplaySettings>") == std::string::npos) return;

            bool changed = false;
            if (gCfg.timeStepSmoothing >= 0) {
                const int smoothFrames = (gCfg.timeStepSmoothing > 0) ? 2 : 0;
                SetXmlIntTag(xml, "TimeStepSmoothingFrames", smoothFrames, changed);
            }

            if (gCfg.useMaximumRefreshRate) {
                int w = 0, h = 0;
                ReadXmlIntTag(xml, "ResolutionWidth", w);
                ReadXmlIntTag(xml, "ResolutionHeight", h);
                const int maxHz = FindMaxRefreshRateHz(w, h);
                if (maxHz > 0) {
                    int curNum = 0, curDen = 1;
                    const bool hasNum = ReadXmlIntTag(xml, "RefreshRateNumerator", curNum);
                    const bool hasDen = ReadXmlIntTag(xml, "RefreshRateDenominator", curDen);
                    const double curHz = (hasNum && hasDen && curDen > 0)
                        ? static_cast<double>(curNum) / static_cast<double>(curDen)
                        : 0.0;
                    // Only overwrite if current rate is noticeably below the monitor's max rate
                    if (std::fabs(curHz - static_cast<double>(maxHz)) > 0.5) {
                        SetXmlIntTag(xml, "RefreshRateNumerator", maxHz, changed);
                        SetXmlIntTag(xml, "RefreshRateDenominator", 1, changed);
                    }
                }
            }

            if (changed) {
                std::ofstream out(relPath, std::ios::binary | std::ios::trunc);
                if (out) {
                    out.write(xml.data(), static_cast<std::streamsize>(xml.size()));
                    Log("spatch: updated %s (maxRefresh=%d timeStepSmoothing=%d)",
                        relPath, gCfg.useMaximumRefreshRate ? 1 : 0, gCfg.timeStepSmoothing);
                }
            }
        }

        static void ApplyDisplaySettingsXml()
        {
            UpdateDisplaySettingsFile("Save\\DisplaySettings.xml");
            UpdateDisplaySettingsFile("data\\DisplaySettings.xml");
        }

        // =====================================================================
        // Engine Hook Trampolines & Detours
        // =====================================================================
        using FogSlicing_t        = void(__fastcall*)(void* mgr, int interval);
        using ActivityTimer_t     = void(__fastcall*)(void* self, float dt);
        using DofParams_t         = void(__fastcall*)(void* self, const float* params);
        using VolumetricFog_t     = void(__fastcall*)(void* self);
        using MaterialOnLoad_t    = void(__fastcall*)(void* material);
        using AnisoWriter_t       = void(__fastcall*)(int exponent);
        using SamplerBuilder_t    = void(__fastcall*)(void* a, void* b);
        using PedSpawnUpdate_t    = void(__fastcall*)(void* mgr, float dt);
        using PedThrottle_t       = void(__fastcall*)();
        using HighFpsAvg_t        = void(__fastcall*)(void* avgWin, float windowSec, float sampleRateHz);
        using PresentBuffer_t     = void(__fastcall*)(void* ctx);
        using NisSetPlayTime_t    = void(__fastcall*)(void* nis, float playTime, bool forceSeek);
        using NisOwnerUpdate_t    = void(__fastcall*)(void* nis, float dt);
        using FrameFlowUpdate_t   = void(__fastcall*)(float dt, void* ctx);
        using CutsceneFlowOwner_t = void(__fastcall*)(void* owner, float dt);
        using TimeDilateApply_t   = void(__fastcall*)();
        using TimeOfDayUpdate_t   = void(__fastcall*)(void* todMgr, float dt);
        using RadarUpdate_t       = void(__fastcall*)(void* radarWidget);
        using RadarSetVisible_t   = void(__fastcall*)(void* radarWidget, void* radarWidget2, bool visible);
        using IsUiPaused_t        = bool(__fastcall*)();
        using IsCharInVehicle_t   = bool(__fastcall*)(void* simObj);

        static FogSlicing_t        gOrigFogSlicing        = nullptr;
        static ActivityTimer_t     gOrigActivityTimer     = nullptr;
        static DofParams_t         gOrigDofParams         = nullptr;
        static VolumetricFog_t     gOrigVolumetricFog     = nullptr;
        static MaterialOnLoad_t    gOrigMaterialOnLoad    = nullptr;
        static AnisoWriter_t       gOrigAnisoWriter       = nullptr;
        static SamplerBuilder_t    gOrigSamplerBuilder    = nullptr;
        static PedSpawnUpdate_t    gOrigPedSpawnUpdate    = nullptr;
        static PedThrottle_t       gOrigPedThrottle       = nullptr;
        static HighFpsAvg_t        gOrigHighFpsAvg        = nullptr;
        static PresentBuffer_t     gOrigPresentBuffer     = nullptr;
        static NisSetPlayTime_t    gOrigNisSetPlayTime    = nullptr;
        static NisOwnerUpdate_t    gOrigNisOwnerUpdate    = nullptr;
        static FrameFlowUpdate_t   gOrigFrameFlowUpdate   = nullptr;
        static CutsceneFlowOwner_t gOrigCutsceneFlowOwner = nullptr;
        static TimeDilateApply_t   gOrigTimeDilateApply   = nullptr;
        static TimeOfDayUpdate_t   gOrigTimeOfDayUpdate   = nullptr;
        static RadarUpdate_t       gOrigRadarUpdate       = nullptr;

        static RadarSetVisible_t   gFnRadarSetVisible     = nullptr;
        static IsUiPaused_t        gFnIsUiPaused          = nullptr;
        static IsCharInVehicle_t   gFnIsCharInVehicle     = nullptr;

        // ---- 1. FixFogSlicing (0x06BD70) ----
        static void __fastcall HookFogSlicing(void* mgr, int interval)
        {
            if (gCfg.enabled && gCfg.fixFogSlicing) {
                if (interval < 1) interval = 1;
                else if (interval > 4) interval = 4;
            }
            gOrigFogSlicing(mgr, interval);
        }

        // ---- 2. FixFrameCountedActivityTimer (0x3DDF90) ----
        static void __fastcall HookActivityTimer(void* self, float dt)
        {
            if (!gCfg.enabled || !gCfg.fixFrameCountedActivityTimer || !self) {
                gOrigActivityTimer(self, dt);
                return;
            }
            auto* timerPtr = reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(self) + 0x1E5C);
            const float before = *timerPtr;
            gOrigActivityTimer(self, dt);
            if (dt >= 0.0f && std::isfinite(dt)) {
                const float after = *timerPtr;
                const float delta = after - before;
                if (delta > 0.0995f && delta <= 0.1005f) {
                    *timerPtr = before + dt * 60.0f * 0.1f;
                }
            }
        }

        // ---- 3. DisableDOF & DisableCutsceneDOF (0x009360) ----
        static void __fastcall HookDofParameters(void* self, const float* params)
        {
            if (gCfg.enabled && params && (gCfg.disableDof || gCfg.disableCutsceneDof)) {
                const bool inCutscene = (*reinterpret_cast<const uint8_t*>(Base() + kRvaInCutsceneDof)) != 0;
                const bool suppress = inCutscene ? gCfg.disableCutsceneDof : gCfg.disableDof;
                if (suppress) {
                    float copy[6];
                    std::memcpy(copy, params, sizeof(copy));
                    copy[3] = 0.0f; // near/far blur strength slot +0x0C
                    copy[5] = 0.0f; // far blur strength slot +0x14
                    gOrigDofParams(self, copy);
                    return;
                }
            }
            gOrigDofParams(self, params);
        }

        // ---- 4. RestoreOriginalFogAndNeon (0x4EF500) ----
        static void __fastcall HookVolumetricFog(void* self)
        {
            if (gCfg.enabled && gCfg.restoreOriginalFogAndNeon) {
                auto* intensity = reinterpret_cast<float*>(Base() + kRvaFogNeonIntensity);
                if (*intensity != 0.0f) {
                    *intensity = 0.0f;
                }
                return; // suppress DE volumetric fog override
            }
            gOrigVolumetricFog(self);
        }

        // ---- 5. RestoreOriginalEyeReflections (0x093890) ----
        static void __fastcall HookMaterialOnLoad(void* material)
        {
            if (gCfg.enabled && gCfg.restoreOriginalEyeReflections && material) {
                struct EyeSpec { uint32_t matUid; uint32_t origDiffuse; uint32_t param2Uid; };
                static constexpr EyeSpec kEyeSpecs[3] = {
                    { 0x73253070u, 0x13C67A2Au, 0x5636CAF9u },
                    { 0xDDEE3C42u, 0xD3BDF81Au, 0x419D5106u },
                    { 0x226C4AA5u, 0x13C67A2Au, 0xD7333651u },
                };
                auto* bytes = reinterpret_cast<uint8_t*>(material);
                uint32_t matUid = 0;
                std::memcpy(&matUid, bytes + 0x18, 4);

                const EyeSpec* spec = nullptr;
                for (const auto& e : kEyeSpecs) {
                    if (e.matUid == matUid) { spec = &e; break; }
                }
                if (spec) {
                    uint32_t magic = 0, paramCount = 0;
                    std::memcpy(&magic,      bytes + 0x30, 4);
                    std::memcpy(&paramCount, bytes + 0x70, 4);
                    if (magic == 0xB4C26312u && paramCount == 7) {
                        // Validate the 4 expected eye shader parameter slots (stride 0x38 starting at +0x80)
                        bool seen[4]{};
                        size_t diffuseOff = 0;
                        uint32_t curDiffuse = 0;
                        bool layoutOk = true;
                        for (size_t i = 0; i < 7; ++i) {
                            const size_t pOff = 0x80 + i * 0x38;
                            uint32_t pName = 0, pType = 0, pVal = 0, pTag = 0;
                            std::memcpy(&pName, bytes + pOff + 0x00, 4);
                            std::memcpy(&pType, bytes + pOff + 0x04, 4);
                            std::memcpy(&pVal,  bytes + pOff + 0x28, 4);
                            std::memcpy(&pTag,  bytes + pOff + 0x30, 4);
                            if (pName == 0x5C19C934u) {
                                if (seen[0] || pType != 0x5C19C934u || pTag != 0x8B5561A1u || pVal != 0x84889C9Cu) { layoutOk = false; break; }
                                seen[0] = true;
                            } else if (pName == 0xDCE06689u) {
                                if (seen[1] || pType != 0xC8377453u || pTag != 0x8B43FABFu) { layoutOk = false; break; }
                                if (pVal != 0xB459B07Cu && pVal != spec->origDiffuse) { layoutOk = false; break; }
                                seen[1] = true;
                                diffuseOff = pOff + 0x28;
                                curDiffuse = pVal;
                            } else if (pName == 0xADBE1A5Au) {
                                if (seen[2] || pType != 0xC8377453u || pTag != 0x8B43FABFu || pVal != spec->param2Uid) { layoutOk = false; break; }
                                seen[2] = true;
                            } else if (pName == 0x0490650Cu) {
                                if (seen[3] || pType != 0xC8377453u || pTag != 0x8B43FABFu || pVal != 0x785D3471u) { layoutOk = false; break; }
                                seen[3] = true;
                            }
                        }
                        if (layoutOk && seen[0] && seen[1] && seen[2] && seen[3] &&
                            diffuseOff == 0x150 && curDiffuse == 0xB459B07Cu) {
                            std::memcpy(bytes + 0x150, &spec->origDiffuse, 4);
                        }
                    }
                }
            }
            gOrigMaterialOnLoad(material);
        }

        // ---- 6. AnisotropicFiltering (0xA21DD0 & 0xA195B0) ----
        static bool ValidAnisoSetting(int v) { return v == 4 || v == 8 || v == 16; }

        static void __fastcall HookAnisoWriter(int exponent)
        {
            if (gCfg.enabled && ValidAnisoSetting(gCfg.anisotropicFiltering)) {
                if (gCfg.anisotropicFiltering == 4)       exponent = 2;
                else if (gCfg.anisotropicFiltering == 8)  exponent = 3;
                else if (gCfg.anisotropicFiltering == 16) exponent = 4;
            }
            gOrigAnisoWriter(exponent);
        }

        static void __fastcall HookSamplerBuilder(void* a, void* b)
        {
            if (gCfg.enabled && ValidAnisoSetting(gCfg.anisotropicFiltering)) {
                auto* anisoPtr = reinterpret_cast<uint32_t*>(Base() + kRvaAnisotropyValue);
                const uint32_t want = static_cast<uint32_t>(gCfg.anisotropicFiltering);
                if (*anisoPtr != want) *anisoPtr = want;
            }
            gOrigSamplerBuilder(a, b);
        }

        // ---- 7. FixPedestrianDensity (0x418400 & 0x40BBB0) ----
        static thread_local bool   tInPedSpawn   = false;
        static thread_local float  tPedDt        = 0.0f;
        static thread_local void*  tPedLastMgr   = nullptr;
        static thread_local double tPedAccum     = 0.0;

        static void __fastcall HookPedSpawnUpdate(void* mgr, float dt)
        {
            if (!gCfg.enabled || !gCfg.fixPedestrianDensity) {
                gOrigPedSpawnUpdate(mgr, dt);
                return;
            }
            const bool prevIn = tInPedSpawn;
            const float prevDt = tPedDt;
            if (!prevIn && mgr != tPedLastMgr) {
                tPedAccum = 0.0;
                tPedLastMgr = mgr;
            }
            tInPedSpawn = true;
            tPedDt = dt;
            gOrigPedSpawnUpdate(mgr, dt);
            tInPedSpawn = prevIn;
            tPedDt = prevDt;
        }

        static void __fastcall HookPedThrottle()
        {
            if (!gCfg.enabled || !gCfg.fixPedestrianDensity || !tInPedSpawn) {
                gOrigPedThrottle();
                return;
            }
            const double dt = static_cast<double>(tPedDt);
            if (!std::isfinite(dt) || dt < 0.0) {
                tPedAccum = 0.0;
                return;
            }
            constexpr double kPeriod = 1.0 / 30.0;
            const double step = (std::min)(dt, 0.25);
            double acc = tPedAccum + step;
            unsigned ticks = static_cast<unsigned>((acc + 1e-9) / kPeriod);
            if (ticks > 1u) {
                ticks = 1u;
                acc = std::fmod(acc, kPeriod);
            } else {
                acc -= static_cast<double>(ticks) * kPeriod;
                if (acc < 0.0 && acc > -1e-9) acc = 0.0;
            }
            tPedAccum = acc;
            for (unsigned i = 0; i < ticks; ++i) {
                gOrigPedThrottle();
            }
        }

        // ---- 8. FixHighFPSAverages (0x17D040) ----
        static void __fastcall HookHighFpsAverages(void* avgWin, float windowSec, float sampleRateHz)
        {
            if (gCfg.enabled && gCfg.fixHighFpsAverages &&
                std::isfinite(windowSec) && std::isfinite(sampleRateHz) &&
                windowSec > 0.0f && sampleRateHz > 0.0f) {
                if (std::fabs(sampleRateHz - 30.0f) <= 0.01f || std::fabs(sampleRateHz - 60.0f) <= 0.01f) {
                    const double count = std::ceil(static_cast<double>(windowSec) * 1000.0) + 2.0;
                    if (std::isfinite(count) && count >= 2.0 && count <= 4096.0) {
                        sampleRateHz = (std::max)(sampleRateHz, 1000.0f);
                    }
                }
            }
            gOrigHighFpsAvg(avgWin, windowSec, sampleRateHz);
        }

        // ---- 9. Cutscene Timing Fixes (0x3E50C0, 0x3E6BF0, 0x590D30, 0x412490) ----
        static thread_local int   tCutsceneDepth     = 0;
        static thread_local int   tNisDepth          = 0;
        static thread_local void* tCutsceneOwner     = nullptr;
        static thread_local float tCutsceneCadenceDt = 0.0f;
        static thread_local float tCutsceneInputDt   = 0.0f;
        static thread_local float tFrameFlowDt       = 0.0f;
        static thread_local void* tNisPtr            = nullptr;
        static thread_local float tNisDt             = 0.0f;

        static thread_local bool  tSceneTrackValid   = false;
        static thread_local void* tSceneLastNis      = nullptr;
        static thread_local void* tSceneLastScene    = nullptr;
        static thread_local float tSceneLastRaw      = 0.0f;
        static thread_local float tSceneLastApplied  = 0.0f;

        static bool IsValidCutsceneDt(float dt)
        {
            return std::isfinite(dt) && dt >= 0.0005f && dt <= 0.1f;
        }

        static bool IsCutscenePausedNow()
        {
            if (gFnIsUiPaused && gFnIsUiPaused()) return true;
            const uint8_t tsActive = *reinterpret_cast<const uint8_t*>(Base() + kRvaTimeScaleActive);
            const float simScale = *reinterpret_cast<const float*>(Base() + kRvaSimTimeScale);
            if (tsActive && std::isfinite(simScale) && simScale == 0.0f) return true;
            return false;
        }

        static float PickFixedCutsceneStep(float measuredDt)
        {
            if (gCfg.cutsceneFps > 0) {
                const int fps = ClampInt(gCfg.cutsceneFps, 15, 1000);
                return 1.0f / static_cast<float>(fps);
            }
            return measuredDt;
        }

        static void __fastcall HookCutsceneFlowOwner(void* owner, float dt)
        {
            if (!gCfg.enabled || (!gCfg.fixCutsceneFps && !gCfg.fixCutsceneZeroDt && !gCfg.fixCutsceneSceneTime)) {
                gOrigCutsceneFlowOwner(owner, dt);
                return;
            }
            const bool outer = (tCutsceneDepth == 0);
            ++tCutsceneDepth;
            if (outer && owner != tCutsceneOwner) {
                tCutsceneOwner = owner;
                tCutsceneCadenceDt = 0.0f;
                tSceneTrackValid = false;
            }
            if (outer && IsValidCutsceneDt(dt)) {
                if (!IsValidCutsceneDt(tCutsceneCadenceDt)) {
                    tCutsceneCadenceDt = dt;
                } else {
                    // Reject 30Hz/60Hz quantization outliers while smoothly adapting to real frame rate
                    const bool looks30HzStep = (tCutsceneCadenceDt <= 0.0175f && std::fabs(dt - (1.0f / 30.0f)) <= 0.0027f);
                    const bool looks60HzStep = (tCutsceneCadenceDt < 0.0158333f && std::fabs(dt - (1.0f / 60.0f)) <= 0.00134f);
                    if (!looks30HzStep && !looks60HzStep) {
                        tCutsceneCadenceDt = tCutsceneCadenceDt * 0.8f + dt * 0.2f;
                    }
                }
            }
            const float prevIn = tCutsceneInputDt;
            tCutsceneInputDt = dt;
            gOrigCutsceneFlowOwner(owner, dt);
            tCutsceneInputDt = prevIn;
            --tCutsceneDepth;
        }

        static void __fastcall HookFrameFlow(float dt, void* ctx)
        {
            float outDt = dt;
            if (gCfg.enabled && gCfg.fixCutsceneZeroDt && tCutsceneDepth > 0 && !IsCutscenePausedNow()) {
                float cadence = IsValidCutsceneDt(tCutsceneCadenceDt) ? tCutsceneCadenceDt
                              : (IsValidCutsceneDt(tCutsceneInputDt) ? tCutsceneInputDt : 0.0f);
                if (gCfg.cutsceneFps > 0) cadence = PickFixedCutsceneStep(cadence);
                if (IsValidCutsceneDt(cadence)) {
                    const float zeroThresh = (std::min)(cadence * 0.05f, 0.0005f);
                    const bool isZeroDt = (dt >= 0.0f && dt < zeroThresh);
                    const bool isTinyDt = (dt > 0.0f && dt < cadence * 0.2f);
                    if (isZeroDt || isTinyDt) {
                        outDt = cadence;
                    }
                }
            }
            tFrameFlowDt = outDt;
            gOrigFrameFlowUpdate(outDt, ctx);
        }

        static void __fastcall HookNisOwnerUpdate(void* nis, float dt)
        {
            if (!gCfg.enabled) {
                gOrigNisOwnerUpdate(nis, dt);
                return;
            }
            const void* prevPtr = tNisPtr;
            const float prevDt  = tNisDt;
            ++tNisDepth;
            tNisPtr = nis;
            tNisDt  = dt;
            gOrigNisOwnerUpdate(nis, dt);
            tNisPtr = const_cast<void*>(prevPtr);
            tNisDt  = prevDt;
            --tNisDepth;
        }

        static void __fastcall HookNisSetPlayTime(void* nis, float playTime, bool forceSeek)
        {
            if (!gCfg.enabled || (!gCfg.fixCutsceneFps && !gCfg.fixCutsceneSceneTime) || !nis) {
                gOrigNisSetPlayTime(nis, playTime, forceSeek);
                return;
            }

            const bool inCutscene = (tCutsceneDepth > 0 || tNisDepth > 0);
            uint32_t nisState = 0;
            void* scenePtr = nullptr;
            std::memcpy(&nisState, reinterpret_cast<const uint8_t*>(nis) + 0x44, 4);
            std::memcpy(&scenePtr, reinterpret_cast<const uint8_t*>(nis) + 0x10, 8);

            const bool paused = inCutscene ? IsCutscenePausedNow() : false;
            float appliedTime = playTime;

            if (!forceSeek && inCutscene && nisState == 4 && scenePtr && !paused && std::isfinite(playTime)) {
                const bool continuous = tSceneTrackValid &&
                                        tSceneLastNis == nis &&
                                        tSceneLastScene == scenePtr &&
                                        playTime >= tSceneLastRaw;
                if (continuous && gCfg.fixCutsceneSceneTime) {
                    float step = 0.0f;
                    if (tNisDepth > 0 && tNisPtr == nis && IsValidCutsceneDt(tNisDt)) step = tNisDt;
                    else if (IsValidCutsceneDt(tFrameFlowDt)) step = tFrameFlowDt;
                    else if (IsValidCutsceneDt(tCutsceneCadenceDt)) step = tCutsceneCadenceDt;
                    else if (IsValidCutsceneDt(tCutsceneInputDt)) step = tCutsceneInputDt;
                    step = PickFixedCutsceneStep(step);

                    if (IsValidCutsceneDt(step)) {
                        const float rawDelta = playTime - tSceneLastRaw;
                        const bool zeroStep = (rawDelta <= 1e-5f);
                        const bool stepped30 = (step <= 0.0175f && std::fabs(rawDelta - (1.0f / 30.0f)) <= 0.0027f);
                        const bool stepped60 = (step < 0.0158333f && std::fabs(rawDelta - (1.0f / 60.0f)) <= 0.00134f);
                        if (zeroStep || stepped30 || stepped60 || std::fabs(tSceneLastApplied - tSceneLastRaw) > 1e-4f) {
                            const float candidate = tSceneLastApplied + step;
                            // Keep timeline smooth while gently bounded to stock clock for A/V lip-sync
                            const float drift = candidate - playTime;
                            if (std::fabs(drift) <= 0.15f) {
                                appliedTime = candidate;
                            }
                        }
                    }
                }
                tSceneTrackValid  = true;
                tSceneLastNis     = nis;
                tSceneLastScene   = scenePtr;
                tSceneLastRaw     = playTime;
                tSceneLastApplied = appliedTime;
            } else {
                tSceneTrackValid = false;
            }

            gOrigNisSetPlayTime(nis, appliedTime, forceSeek);
        }

        // ---- 10. DisableDrivebySlowMo & DisableStuntSlowMo (0x300F80) ----
        static void __fastcall HookTimeDilateApply()
        {
            gOrigTimeDilateApply();
            if (!gCfg.enabled || (!gCfg.disableDrivebySlowMo && !gCfg.disableStuntSlowMo)) return;

            auto* scalePtr = reinterpret_cast<float*>(Base() + kRvaTimeScaleFloat);
            const float scale = *scalePtr;
            if (scale > 0.0f && scale < 1.0f) {
                const bool isStunt   = gCfg.disableStuntSlowMo   && (std::fabs(scale - 0.30f) <= 0.02f);
                const bool isDriveby = gCfg.disableDrivebySlowMo && (scale >= 0.45f && scale <= 0.98f);
                if (isStunt || isDriveby) {
                    *scalePtr = 1.0f;
                    *reinterpret_cast<uint8_t*>(Base() + kRvaTimeScaleActive) = 0;
                }
            }
        }

        // ---- 11. GTAVITimeClock (0x06BFD0) ----
        static void __fastcall HookTimeOfDayUpdate(void* todMgr, float dt)
        {
            if (gCfg.enabled && gCfg.gtaViTimeClock && todMgr) {
                const float secondsOfDay = *reinterpret_cast<const float*>(reinterpret_cast<uintptr_t>(todMgr) + 0x24);
                const float timeScale    = *reinterpret_cast<const float*>(reinterpret_cast<uintptr_t>(todMgr) + 0x20);
                // Stock engine runs 1.0x from 03:00..21:00 and 1.33x at night
                const bool isDay = (secondsOfDay >= 10800.0f && secondsOfDay <= 75600.0f);
                const float stockRate = (isDay ? 1.0f : 1.33f) * timeScale;
                if (stockRate > 0.0f) {
                    const float dayMins = static_cast<float>(ClampInt(gCfg.gtaViTimeClockDayMinutes, 1, 1440));
                    const float targetRate = 86400.0f / (dayMins * 60.0f);
                    dt = dt * (targetRate / stockRate);
                }
            }
            gOrigTimeOfDayUpdate(todMgr, dt);
        }

        // ---- 12. DynamicRadar (0x5E5970 + 0x5E1BE0) ----
        static std::atomic<bool> gDynamicRadarNeedsRestore{false};

        static void __fastcall HookRadarUpdate(void* radarWidget)
        {
            if (radarWidget && gFnRadarSetVisible) {
                const bool wantDynamic = gCfg.enabled && gCfg.dynamicRadar;
                if (wantDynamic) {
                    void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
                    if (player && gFnIsCharInVehicle) {
                        const bool inVehicle = gFnIsCharInVehicle(player);
                        const uint32_t camMode = *reinterpret_cast<const uint32_t*>(Base() + kRvaCameraModeUint);
                        const bool visible = inVehicle || (camMode == 2u);
                        *reinterpret_cast<uint8_t*>(Base() + kRvaRadarVisibleBool) = visible ? 1 : 0;
                        void* hud = *reinterpret_cast<void**>(Base() + kRvaHudSingletonPtr);
                        if (hud) {
                            *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(hud) + 0xBE8) = 1;
                        }
                        gFnRadarSetVisible(radarWidget, radarWidget, visible);
                        gDynamicRadarNeedsRestore.store(true, std::memory_order_relaxed);
                    }
                } else if (gDynamicRadarNeedsRestore.exchange(false, std::memory_order_relaxed)) {
                    // User just disabled DynamicRadar in Mod Manager -> immediately restore minimap
                    *reinterpret_cast<uint8_t*>(Base() + kRvaRadarVisibleBool) = 1;
                    void* hud = *reinterpret_cast<void**>(Base() + kRvaHudSingletonPtr);
                    if (hud) {
                        *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(hud) + 0xBE8) = 1;
                    }
                    gFnRadarSetVisible(radarWidget, radarWidget, true);
                }
            }
            gOrigRadarUpdate(radarWidget);
        }

        // =====================================================================
        // SpeedRumble (XInputSetState IAT Hook + Vehicle Speed from SpatchFrame)
        // =====================================================================
        struct XInputVibration
        {
            WORD wLeftMotorSpeed;
            WORD wRightMotorSpeed;
        };
        using XInputSetState_t = DWORD(WINAPI*)(DWORD dwUserIndex, XInputVibration* pVibration);
        static XInputSetState_t gOrigXInputSetState = nullptr;

        static std::atomic<float>    gSpeedRumbleNorm{0.0f};
        static std::atomic<uint64_t> gSpeedRumbleFrame{0};
        static std::atomic<uint64_t> gGlobalFrameCount{0};

        static DWORD WINAPI HookXInputSetState(DWORD dwUserIndex, XInputVibration* pVibration)
        {
            XInputVibration localVib{};
            XInputVibration* passVib = pVibration;
            if (pVibration && gCfg.enabled && gCfg.speedRumble && dwUserIndex == 0) {
                const uint64_t curFrame  = gGlobalFrameCount.load(std::memory_order_relaxed);
                const uint64_t lastFrame = gSpeedRumbleFrame.load(std::memory_order_relaxed);
                const float norm = (curFrame <= lastFrame + 45)
                    ? gSpeedRumbleNorm.load(std::memory_order_relaxed)
                    : 0.0f;
                if (norm > 0.0f) {
                    localVib = *pVibration;
                    const WORD motor = static_cast<WORD>(ClampInt(static_cast<int>(norm * 65535.0f), 0, 65535));
                    if (localVib.wLeftMotorSpeed  < motor) localVib.wLeftMotorSpeed  = motor;
                    if (localVib.wRightMotorSpeed < motor) localVib.wRightMotorSpeed = motor;
                    passVib = &localVib;
                }
            }
            return gOrigXInputSetState ? gOrigXInputSetState(dwUserIndex, passVib) : ERROR_DEVICE_NOT_CONNECTED;
        }

        static bool InstallXInputIatHook()
        {
            const uintptr_t base = Base();
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
            if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
            const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (!dir.VirtualAddress || !dir.Size) return false;

            auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
            for (; desc->Name; ++desc) {
                const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
                if (_stricmp(dllName, "XINPUT9_1_0.dll") != 0 &&
                    _stricmp(dllName, "XINPUT1_4.dll")   != 0 &&
                    _stricmp(dllName, "XINPUT1_3.dll")   != 0) {
                    continue;
                }
                const DWORD origFirstRva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
                auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + origFirstRva);
                auto* iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);
                for (; origThunk->u1.AddressOfData && iatThunk->u1.Function; ++origThunk, ++iatThunk) {
                    if (IMAGE_SNAP_BY_ORDINAL64(origThunk->u1.Ordinal)) continue;
                    auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
                    if (std::strcmp(byName->Name, "XInputSetState") == 0) {
                        DWORD oldProt = 0;
                        if (!VirtualProtect(&iatThunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt))
                            return false;
                        gOrigXInputSetState = reinterpret_cast<XInputSetState_t>(iatThunk->u1.Function);
                        iatThunk->u1.Function = reinterpret_cast<ULONGLONG>(&HookXInputSetState);
                        DWORD tmp = 0;
                        VirtualProtect(&iatThunk->u1.Function, sizeof(void*), oldProt, &tmp);
                        Log("spatch: hooked XInputSetState IAT (%s)", dllName);
                        return true;
                    }
                }
            }
            return false;
        }

        // =====================================================================
        // AgX Tonemapping (Embedded SPatchTonemapping.hlsl + Live Shader Swap)
        // =====================================================================
        static const char kAgxTonemappingHlsl[] = R"HLSL(
#ifndef SPATCH_AGX_EXPOSURE
#define SPATCH_AGX_EXPOSURE 1.0
#endif

#ifndef SPATCH_AGX_STRENGTH
#define SPATCH_AGX_STRENGTH 1.0
#endif

#ifndef SPATCH_AGX_FULL_STRENGTH
#define SPATCH_AGX_FULL_STRENGTH 1
#endif

#ifndef SPATCH_AGX_LOOK
#define SPATCH_AGX_LOOK 1
#endif

#ifndef SPATCH_AGX_DEBUG_BLOOM
#define SPATCH_AGX_DEBUG_BLOOM 0
#endif

cbuffer cbShaderParams : register(b0)
{
  struct
  {
    float4 Value0;
    float4 Value1;
    float4 Value2;
    float4 Value3;
    float4 Value4;
    float4 Value5;
    float4 Value6;
    float4 Value7;
  } cbShaderParams : packoffset(c0);
}

SamplerState _texDiffuse_s : register(s0);
SamplerState _texHDRBloom_s : register(s1);
Texture2D<float4> texDiffuse : register(t0);
Texture2D<float4> texHDRBloom : register(t1);

float3 LinearSrgbToLinearRec2020(float3 color)
{
  return float3(
    dot(color, float3(0.6274, 0.3293, 0.0433)),
    dot(color, float3(0.0691, 0.9195, 0.0113)),
    dot(color, float3(0.0164, 0.0880, 0.8956)));
}

float3 LinearRec2020ToLinearSrgb(float3 color)
{
  return float3(
    dot(color, float3(1.6605, -0.5876, -0.0728)),
    dot(color, float3(-0.1246, 1.1329, -0.0083)),
    dot(color, float3(-0.0182, -0.1006, 1.1187)));
}

float3 AgxInset(float3 color)
{
  return float3(
    dot(color, float3(0.856627153315983, 0.0951212405381588, 0.0482516061458583)),
    dot(color, float3(0.137318972929847, 0.761241990602591, 0.101439036467562)),
    dot(color, float3(0.11189821299995, 0.0767994186031903, 0.811302368396859)));
}

float3 AgxOutset(float3 color)
{
  return float3(
    dot(color, float3(1.1271005818144368, -0.11060664309660323, -0.016493938717834573)),
    dot(color, float3(-0.1413297634984383, 1.157823702216272, -0.016493938717834257)),
    dot(color, float3(-0.14132976349843826, -0.11060664309660294, 1.2519364065950405)));
}

float3 AgxDefaultContrastApprox(float3 x)
{
  const float3 x2 = x * x;
  const float3 x4 = x2 * x2;
  const float3 x6 = x4 * x2;
  return -17.86 * x6 * x
       + 78.01 * x6
       - 126.7 * x4 * x
       + 92.06 * x4
       - 28.72 * x2 * x
       + 4.361 * x2
       - 0.1718 * x
       + 0.002857;
}

float3 AgxToLinearSrgb(float3 color)
{
  static const float AgxMinEv = -12.47393;
  static const float AgxMaxEv = 4.026069;
  static const float AgxMiddleGrayLog = 10.0 / 16.5;
  static const float AgxShadowChromaStart = 0.05;
  static const float AgxShadowChromaEnd = 0.20;
  static const float AgxHighlightChromaStart = 0.80;
  static const float AgxHighlightChromaEnd = 0.95;
  static const float AgxMidtoneSaturation = 1.04;
  static const float AgxHighlightSaturation = 1.02;

  color *= SPATCH_AGX_EXPOSURE;
  color = LinearSrgbToLinearRec2020(color);
  color = AgxInset(color);
  color = log2(max(color, 1e-10));
  color = saturate((color - AgxMinEv) / (AgxMaxEv - AgxMinEv));
#if SPATCH_AGX_LOOK == 1
  const float3 contrastBlend =
    smoothstep(0.35, AgxMiddleGrayLog, color);
  const float3 contrast = lerp(1.10, 1.25, contrastBlend);
  color = saturate((color - AgxMiddleGrayLog) * contrast + AgxMiddleGrayLog);
#elif SPATCH_AGX_LOOK != 0
#error Unsupported SPATCH_AGX_LOOK value
#endif
  color = AgxDefaultContrastApprox(color);
#if SPATCH_AGX_LOOK == 1
  const float lookLuminance =
    dot(color, float3(0.2126, 0.7152, 0.0722));
  const float lookPeak = max(color.x, max(color.y, color.z));
  const float shadowWeight =
    smoothstep(AgxShadowChromaStart, AgxShadowChromaEnd, lookPeak);
  const float highlightWeight =
    smoothstep(AgxHighlightChromaStart, AgxHighlightChromaEnd, lookPeak);
  const float shadowToMidtoneSaturation =
    lerp(1.0, AgxMidtoneSaturation, shadowWeight);
  const float lookSaturation =
    lerp(shadowToMidtoneSaturation, AgxHighlightSaturation, highlightWeight);
  color = lookLuminance + lookSaturation * (color - lookLuminance);
#endif
  color = AgxOutset(color);
  color = pow(max(color, 0.0), 2.2);
  color = LinearRec2020ToLinearSrgb(color);
  return saturate(color);
}

float SrgbEncodeChannel(float value)
{
  value = saturate(value);
  return value <= 0.0031308
    ? 12.92 * value
    : 1.055 * pow(value, 1.0 / 2.4) - 0.055;
}

float3 AgxToDisplaySrgb(float3 color)
{
  const float3 linearColor = AgxToLinearSrgb(color);
  return float3(
    SrgbEncodeChannel(linearColor.x),
    SrgbEncodeChannel(linearColor.y),
    SrgbEncodeChannel(linearColor.z));
}

float3 LimitDisplayPeak(float3 color)
{
  static const float AgxDisplayPeakLimit = 252.0 / 255.0;
  const float peak = max(color.x, max(color.y, color.z));
  [branch]
  if (peak > AgxDisplayPeakLimit)
  {
    color *= AgxDisplayPeakLimit / peak;
  }
  return color;
}

float FiniteOrZero(float value)
{
  return (value == value && abs(value) <= 65504.0) ? value : 0.0;
}

float GameWhiteScale()
{
  return clamp(FiniteOrZero(cbShaderParams.Value0.y), 1e-4, 1e4);
}

float GameGammaExponent()
{
  return clamp(FiniteOrZero(cbShaderParams.Value0.w), 1e-2, 8.0);
}

float3 FiniteOrZero(float3 value)
{
  return float3(
    FiniteOrZero(value.x),
    FiniteOrZero(value.y),
    FiniteOrZero(value.z));
}

float3 DecodeSceneEncoding(float3 encodedScene)
{
  static const float MaxFiniteSceneEncoding = 1.04 - 1e-5;
  encodedScene = clamp(
    FiniteOrZero(encodedScene), 0.0, MaxFiniteSceneEncoding);
  return min(
    0.2 * encodedScene / max(1.04 - encodedScene, 1e-5), 65504.0);
}

float3 StockToneMap(float3 scene, float gameWhiteScale)
{
  const float3 stockInput = max(scene - 0.004, 0.0);
  return stockInput * (6.2 * stockInput + 0.5)
       / (stockInput * (6.2 * stockInput + 1.7) + 0.06)
       / gameWhiteScale;
}

void main(
  float4 position : SV_Position0,
  float2 texcoord : TEXCOORD0,
  out float4 output : SV_Target0)
{
  const float3 encodedScene = texDiffuse.Sample(_texDiffuse_s, texcoord).rgb;
  const float4 sampledBloom = texHDRBloom.Sample(_texHDRBloom_s, texcoord);
  const float4 bloom = float4(
    FiniteOrZero(sampledBloom.rgb), FiniteOrZero(sampledBloom.a));
  const float3 linearScene = DecodeSceneEncoding(encodedScene);
  const float3 exposedScene = min(max(
    linearScene * (1.0 + bloom.a * (linearScene - 1.0)), 0.0), 65504.0);

  const float gameWhiteScale = GameWhiteScale();
  const float3 agx =
    AgxToDisplaySrgb(max(exposedScene, 0.0)) / gameWhiteScale;
#if SPATCH_AGX_FULL_STRENGTH
  const float3 mapped = agx;
#else
  const float3 stock = StockToneMap(exposedScene, gameWhiteScale);
  const float3 mapped = lerp(stock, agx, SPATCH_AGX_STRENGTH);
#endif

  const float3 withBloom = 1.0 - (1.0 - bloom.rgb) * (1.0 - mapped);
  const float3 composed = pow(
    min(max(withBloom, 0.0), 65504.0), GameGammaExponent());
#if SPATCH_AGX_FULL_STRENGTH
  output.rgb = LimitDisplayPeak(composed);
#else
  output.rgb = lerp(
    composed, LimitDisplayPeak(composed), SPATCH_AGX_STRENGTH);
#endif
  output.a = 1.0;
}
)HLSL";

        using D3DCompile_t = HRESULT(WINAPI*)(
            LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
            const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude,
            LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
            ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs);

        using CreatePixelShader_t = HRESULT(STDMETHODCALLTYPE*)(
            ID3D11Device* self, const void* pShaderBytecode, SIZE_T BytecodeLength,
            ID3D11ClassLinkage* pClassLinkage, ID3D11PixelShader** ppPixelShader);

        using PSSetShader_t = void(STDMETHODCALLTYPE*)(
            ID3D11DeviceContext* self, ID3D11PixelShader* pPixelShader,
            ID3D11ClassInstance* const* ppClassInstances, UINT NumClassInstances);

        static CreatePixelShader_t gOrigCreatePixelShader = nullptr;
        static PSSetShader_t       gOrigPSSetShader       = nullptr;
        static D3DCompile_t        gFnD3DCompile          = nullptr;
        static SRWLOCK             gAgxLock               = SRWLOCK_INIT;
        static bool                gAgxHooksInstalled     = false;
        static ID3D11Device*       gAgxDevice             = nullptr;
        static ID3D11PixelShader*  gStockTonemapPS        = nullptr;
        static ID3D11PixelShader*  gAgxTonemapPS          = nullptr;
        static std::atomic<bool>   gAgxNeedsCompile{true};
        static thread_local int    tAgxCompileDepth       = 0;

        static uint32_t IeeeCrc32(const uint8_t* data, size_t len)
        {
            static uint32_t table[256];
            static bool init = false;
            if (!init) {
                for (uint32_t i = 0; i < 256; ++i) {
                    uint32_t c = i;
                    for (int k = 0; k < 8; ++k)
                        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                    table[i] = c;
                }
                init = true;
            }
            uint32_t crc = 0xFFFFFFFFu;
            for (size_t i = 0; i < len; ++i) {
                crc = (crc >> 8) ^ table[(crc ^ data[i]) & 0xFFu];
            }
            return ~crc;
        }

        static bool IsStockTonemapShader(const void* bytecode, SIZE_T len)
        {
            if (!bytecode || len != 0x73C) return false;
            const auto* b = static_cast<const uint8_t*>(bytecode);
            if (std::memcmp(b, "DXBC", 4) != 0) return false;
            static constexpr uint8_t kExpectedDigest[16] = {
                0x08,0xCD,0x71,0xA4,0x19,0x9D,0x73,0xDF,
                0x31,0x4A,0x99,0xE7,0x7C,0x92,0x3E,0xCA
            };
            if (std::memcmp(b + 4, kExpectedDigest, 16) != 0) return false;
            return IeeeCrc32(b, len) == 0x67843125u;
        }

        static bool LoadD3DCompiler()
        {
            if (gFnD3DCompile) return true;
            HMODULE mod = LoadLibraryA("D3DCompiler_47.dll");
            if (!mod) mod = LoadLibraryA("D3DCompiler_43.dll");
            if (!mod) {
                Log("spatch: AgX D3DCompiler_47/43.dll load failed");
                return false;
            }
            gFnD3DCompile = reinterpret_cast<D3DCompile_t>(GetProcAddress(mod, "D3DCompile"));
            if (!gFnD3DCompile) {
                Log("spatch: AgX D3DCompile export missing");
                return false;
            }
            return true;
        }

        static bool CompileAgxShader(ID3D11Device* device)
        {
            if (!device || !LoadD3DCompiler()) return false;

            const double strength = static_cast<double>(ClampInt(gCfg.agxStrength, 0, 100)) / 100.0;
            const double exposure = static_cast<double>(ClampInt(gCfg.agxExposure, 25, 400)) / 100.0;
            const bool fullStrength = (strength >= 1.0);
            const int look = (gCfg.agxLook == 0) ? 0 : 1;

            char strStrength[32]{}, strExposure[32]{};
            std::snprintf(strStrength, sizeof(strStrength), "%.9g", strength);
            std::snprintf(strExposure, sizeof(strExposure), "%.9g", exposure);

            const D3D_SHADER_MACRO macros[] = {
                { "SPATCH_AGX_EXPOSURE",      strExposure },
                { "SPATCH_AGX_STRENGTH",      strStrength },
                { "SPATCH_AGX_FULL_STRENGTH", fullStrength ? "1" : "0" },
                { "SPATCH_AGX_LOOK",          look ? "1" : "0" },
                { "SPATCH_AGX_DEBUG_BLOOM",   "0" },
                { nullptr,                    nullptr }
            };

            ID3DBlob* blob = nullptr;
            ID3DBlob* err  = nullptr;
            // Flags1 = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS (0x4A800 in SPatch)
            HRESULT hr = gFnD3DCompile(
                kAgxTonemappingHlsl, std::strlen(kAgxTonemappingHlsl),
                "SPatchTonemapping.hlsl", macros, nullptr,
                "main", "ps_4_0", 0x00008000u /* OPT_L3 */ | 0x00000800u /* STRICT */, 0,
                &blob, &err);
            if (FAILED(hr) || !blob) {
                if (err) {
                    Log("spatch: AgX compile FAILED hr=0x%08X: %s",
                        static_cast<unsigned>(hr), static_cast<const char*>(err->GetBufferPointer()));
                    err->Release();
                } else {
                    Log("spatch: AgX compile FAILED hr=0x%08X", static_cast<unsigned>(hr));
                }
                if (blob) blob->Release();
                return false;
            }
            if (err) err->Release();

            ID3D11PixelShader* newPs = nullptr;
            ++tAgxCompileDepth;
            hr = gOrigCreatePixelShader
                ? gOrigCreatePixelShader(device, blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &newPs)
                : device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &newPs);
            --tAgxCompileDepth;
            const SIZE_T compiledSize = blob->GetBufferSize();
            blob->Release();

            if (FAILED(hr) || !newPs) {
                Log("spatch: AgX CreatePixelShader FAILED hr=0x%08X", static_cast<unsigned>(hr));
                return false;
            }

            if (gAgxTonemapPS) gAgxTonemapPS->Release();
            gAgxTonemapPS = newPs;
            gAgxDevice    = device;
            Log("spatch: AgX shader compiled (%zu bytes, look=%s, strength=%d%%, exposure=%d%%)",
                static_cast<size_t>(compiledSize), look ? "MediumHigh" : "Neutral",
                gCfg.agxStrength, gCfg.agxExposure);
            return true;
        }

        static HRESULT STDMETHODCALLTYPE HookCreatePixelShader(
            ID3D11Device* self, const void* pShaderBytecode, SIZE_T BytecodeLength,
            ID3D11ClassLinkage* pClassLinkage, ID3D11PixelShader** ppPixelShader)
        {
            HRESULT hr = gOrigCreatePixelShader(self, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
            if (SUCCEEDED(hr) && tAgxCompileDepth == 0 && ppPixelShader && *ppPixelShader &&
                IsStockTonemapShader(pShaderBytecode, BytecodeLength)) {
                gStockTonemapPS = *ppPixelShader;
                gAgxDevice = self;
                gAgxNeedsCompile.store(true, std::memory_order_release);
                Log("spatch: captured stock pre-HUD tonemap pixel shader 0x%p (CRC 0x67843125)",
                    static_cast<void*>(gStockTonemapPS));
            }
            return hr;
        }

        static void STDMETHODCALLTYPE HookPSSetShader(
            ID3D11DeviceContext* self, ID3D11PixelShader* pPixelShader,
            ID3D11ClassInstance* const* ppClassInstances, UINT NumClassInstances)
        {
            if (pPixelShader && pPixelShader == gStockTonemapPS && gCfg.enabled && gCfg.agx) {
                if (gAgxNeedsCompile.exchange(false, std::memory_order_acq_rel) || !gAgxTonemapPS) {
                    ID3D11Device* dev = nullptr;
                    self->GetDevice(&dev);
                    if (dev) {
                        CompileAgxShader(dev);
                        dev->Release();
                    }
                }
                if (gAgxTonemapPS) {
                    gOrigPSSetShader(self, gAgxTonemapPS, ppClassInstances, NumClassInstances);
                    return;
                }
            }
            gOrigPSSetShader(self, pPixelShader, ppClassInstances, NumClassInstances);
        }

        static void EnsureAgxHooksAttached(ID3D11Device* device)
        {
            if (gAgxHooksInstalled || !device) return;
            AcquireSRWLockExclusive(&gAgxLock);
            if (!gAgxHooksInstalled) {
                void** devVtbl = *reinterpret_cast<void***>(device);
                void* createPs = devVtbl[15]; // ID3D11Device::CreatePixelShader
                ID3D11DeviceContext* ctx = nullptr;
                device->GetImmediateContext(&ctx);
                void* psSet = nullptr;
                if (ctx) {
                    void** ctxVtbl = *reinterpret_cast<void***>(ctx);
                    psSet = ctxVtbl[9]; // ID3D11DeviceContext::PSSetShader
                    ctx->Release();
                }

                bool okCreate = false, okSet = false;
                if (createPs &&
                    MH_CreateHook(createPs, reinterpret_cast<void*>(&HookCreatePixelShader),
                                  reinterpret_cast<void**>(&gOrigCreatePixelShader)) == MH_OK &&
                    MH_EnableHook(createPs) == MH_OK) {
                    okCreate = true;
                }
                if (psSet &&
                    MH_CreateHook(psSet, reinterpret_cast<void*>(&HookPSSetShader),
                                  reinterpret_cast<void**>(&gOrigPSSetShader)) == MH_OK &&
                    MH_EnableHook(psSet) == MH_OK) {
                    okSet = true;
                }
                gAgxHooksInstalled = true;
                Log("spatch: AgX D3D11 hooks attached (CreatePixelShader=%d, PSSetShader=%d)",
                    okCreate ? 1 : 0, okSet ? 1 : 0);
            }
            ReleaseSRWLockExclusive(&gAgxLock);
        }

        static void __fastcall HookPresentBuffer(void* ctx)
        {
            if (!gAgxHooksInstalled) {
                auto* chain = *reinterpret_cast<IDXGISwapChain**>(Base() + 0x2439B10);
                if (chain) {
                    ID3D11Device* dev = nullptr;
                    if (SUCCEEDED(chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) && dev) {
                        EnsureAgxHooksAttached(dev);
                        dev->Release();
                    }
                }
            }
            gOrigPresentBuffer(ctx);
        }

        // =====================================================================
        // CustomFrameLimiter (RTSS-style Hybrid Sleep + QPC Busy-Wait)
        // =====================================================================
        using TimePeriod_t = UINT(WINAPI*)(UINT uPeriod);
        static TimePeriod_t gFnTimeBeginPeriod = nullptr;
        static TimePeriod_t gFnTimeEndPeriod   = nullptr;
        static bool         gTimerPeriodActive = false;
        static int64_t      gQpcFreq           = 0;
        static int64_t      gNextFrameTick     = 0;
        static int          gLastLimiterFps    = 0;

        static void SetHighResTimer(bool enable)
        {
            if (gTimerPeriodActive == enable) return;
            if (!gFnTimeBeginPeriod) {
                HMODULE winmm = LoadLibraryA("winmm.dll");
                if (winmm) {
                    gFnTimeBeginPeriod = reinterpret_cast<TimePeriod_t>(GetProcAddress(winmm, "timeBeginPeriod"));
                    gFnTimeEndPeriod   = reinterpret_cast<TimePeriod_t>(GetProcAddress(winmm, "timeEndPeriod"));
                }
            }
            if (enable && gFnTimeBeginPeriod) {
                gFnTimeBeginPeriod(1);
                gTimerPeriodActive = true;
            } else if (!enable && gFnTimeEndPeriod) {
                gFnTimeEndPeriod(1);
                gTimerPeriodActive = false;
            }
        }

        // =====================================================================
        // In-Memory FXAA -> SMAA UI String Override Cache
        // =====================================================================
        static SRWLOCK gStrCacheLock = SRWLOCK_INIT;
        static std::unordered_map<std::string, std::string> gStrCache;

        // =====================================================================
        // INI Persistence Helpers
        // =====================================================================
        static void SaveBool(const char* sec, const char* key, bool v)
        {
            if (!gIniPath[0]) return;
            WritePrivateProfileStringA(sec, key, v ? "1" : "0", gIniPath);
        }

        static void SaveInt(const char* sec, const char* key, int v)
        {
            if (!gIniPath[0]) return;
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%d", v);
            WritePrivateProfileStringA(sec, key, buf, gIniPath);
        }

        static void SaveStr(const char* sec, const char* key, const char* v)
        {
            if (!gIniPath[0]) return;
            WritePrivateProfileStringA(sec, key, v, gIniPath);
        }

        static void LoadConfigFromIni()
        {
            auto rdBool = [](const char* sec, const char* key, bool def) -> bool {
                return GetPrivateProfileIntA(sec, key, def ? 1 : 0, gIniPath) != 0;
            };
            auto rdInt = [](const char* sec, const char* key, int def) -> int {
                return static_cast<int>(GetPrivateProfileIntA(sec, key, def, gIniPath));
            };

            gCfg.enabled = rdBool("SPatch", "Enabled", true);

            // [Stability]
            gCfg.fixFirstRunResolution        = rdBool("Stability", "FixFirstRunResolution", true);
            gCfg.remove120FpsCap              = rdBool("Stability", "Remove120FPSCap",
                                                rdBool("Display", "Remove120FPSCap", true));
            gCfg.fixOnlineProbeStall          = rdBool("Stability", "FixOnlineProbeStall", true);
            gCfg.fixFileLoadCoreSpin          = rdBool("Stability", "FixFileLoadCoreSpin", true);
            gCfg.fixFogSlicing                = rdBool("Stability", "FixFogSlicing", true);
            gCfg.fixFileTimestampUpdates      = rdBool("Stability", "FixFileTimestampUpdates", true);
            gCfg.fixAudioFileOpen             = rdBool("Stability", "FixAudioFileOpen", true);
            gCfg.fixLargeFileSizes            = rdBool("Stability", "FixLargeFileSizes", true);
            gCfg.fixContactListOverflow       = rdBool("Stability", "FixContactListOverflow", true);
            gCfg.fixVramReporting             = rdBool("Stability", "FixVRAMReporting",
                                                rdBool("Graphics", "FixVRAMReporting", true));
            gCfg.fixScaleformTimerOverflow    = rdBool("Stability", "FixScaleformTimerOverflow", true);
            gCfg.fixFrameCountedActivityTimer = rdBool("Stability", "FixFrameCountedActivityTimer", true);

            // [Graphics]
            gCfg.disableDof                    = rdBool("Graphics", "DisableDOF", true);
            gCfg.disableCutsceneDof            = rdBool("Graphics", "DisableCutsceneDOF", false);
            gCfg.restoreOriginalFogAndNeon     = rdBool("Graphics", "RestoreOriginalFogAndNeon", true);
            gCfg.restoreOriginalEyeReflections = rdBool("Graphics", "RestoreOriginalEyeReflections", true);
            gCfg.improveSphericalReflections   = rdBool("Graphics", "ImproveSphericalReflections", true);
            gCfg.sphericalReflectionWidth      = rdInt("Graphics", "SphericalReflectionWidth", 0);
            if (gCfg.sphericalReflectionWidth != 0)
                gCfg.sphericalReflectionWidth  = ClampInt(gCfg.sphericalReflectionWidth, 1280, 4096);
            gCfg.fixPedestrianDensity          = rdBool("Graphics", "FixPedestrianDensity", true);
            gCfg.fixHighFpsAverages            = rdBool("Graphics", "FixHighFPSAverages", true);

            // [TextureFiltering]
            int af = rdInt("TextureFiltering", "AnisotropicFiltering", 16);
            if (af != -1 && af != 4 && af != 8 && af != 16) af = 16;
            gCfg.anisotropicFiltering          = af;
            gCfg.forceAnisotropicFiltering     = rdBool("TextureFiltering", "ForceAnisotropicFiltering", true);

            // [Tonemapping]
            gCfg.agx         = rdBool("Tonemapping", "AgX", true);
            char lookBuf[64]{};
            GetPrivateProfileStringA("Tonemapping", "AgXLook", "MediumHigh", lookBuf, sizeof(lookBuf), gIniPath);
            gCfg.agxLook     = (_stricmp(lookBuf, "Neutral") == 0) ? 0 : 1;
            gCfg.agxStrength = ClampInt(rdInt("Tonemapping", "AgXStrength", 100), 0, 100);
            gCfg.agxExposure = ClampInt(rdInt("Tonemapping", "AgXExposure", 100), 25, 400);

            // [Display]
            gCfg.customFrameLimiter    = rdBool("Display", "CustomFrameLimiter", false);
            int fpsCap                 = rdInt("Display", "CustomFrameLimiterFPS", 0);
            gCfg.customFrameLimiterFps = (fpsCap <= 0) ? 0 : ClampInt(fpsCap, 30, 1000);
            gCfg.useMaximumRefreshRate = rdBool("Display", "UseMaximumRefreshRate", true);
            gCfg.timeStepSmoothing     = ClampInt(rdInt("Display", "TimeStepSmoothing",
                                         rdInt("Cutscenes", "TimeStepSmoothing", 0)), -1, 1);
            gCfg.smaaUiLabel           = rdBool("Display", "SmaaUiLabel", false);

            // [Cutscenes]
            gCfg.fixCutsceneFps       = rdBool("Cutscenes", "FixCutsceneFPS", true);
            int cFps                  = rdInt("Cutscenes", "CutsceneFPS", 0);
            gCfg.cutsceneFps          = (cFps <= 0) ? 0 : ClampInt(cFps, 15, 1000);
            gCfg.fixCutsceneZeroDt    = rdBool("Cutscenes", "FixCutsceneZeroDT", true);
            gCfg.fixCutsceneSceneTime = rdBool("Cutscenes", "FixCutsceneSceneTime", true);

            // [Input]
            gCfg.forceRawMouseInput         = rdBool("Input", "ForceRawMouseInput", true);
            gCfg.disableCameraSmoothing     = rdBool("Input", "DisableCameraSmoothing", true);
            int ldz = rdInt("Input", "LeftStickDeadzone", -1);
            int rdz = rdInt("Input", "RightStickDeadzone", -1);
            gCfg.leftStickDeadzone          = (ldz < 0) ? -1 : ClampInt(ldz, 0, 95);
            gCfg.rightStickDeadzone         = (rdz < 0) ? -1 : ClampInt(rdz, 0, 95);
            gCfg.speedRumble                = rdBool("Input", "SpeedRumble", true);
            gCfg.speedRumbleStartKmh        = ClampInt(rdInt("Input", "SpeedRumbleStartKmh", 70), 1, 300);
            gCfg.speedRumbleFullKmh         = ClampInt(rdInt("Input", "SpeedRumbleFullKmh", 150),
                                                       gCfg.speedRumbleStartKmh + 1, 400);
            gCfg.speedRumbleStrengthPercent = ClampInt(rdInt("Input", "SpeedRumbleStrengthPercent", 1), 0, 100);

            // [Gameplay]
            gCfg.disableDrivebySlowMo     = rdBool("Gameplay", "DisableDrivebySlowMo", false);
            gCfg.disableStuntSlowMo       = rdBool("Gameplay", "DisableStuntSlowMo", false);
            gCfg.gtaViTimeClock           = rdBool("Gameplay", "GTAVITimeClock", true);
            gCfg.gtaViTimeClockDayMinutes = ClampInt(rdInt("Gameplay", "GTAVITimeClockDayMinutes", 144), 1, 1440);
            gCfg.hideCopRadarIcons        = rdBool("Gameplay", "HideCopRadarIcons", false);
            gCfg.dynamicRadar             = rdBool("Gameplay", "DynamicRadar", false);
        }

        static void SaveAllConfigToIni()
        {
            SaveBool("SPatch", "Enabled", gCfg.enabled);

            SaveBool("Stability", "FixFirstRunResolution",        gCfg.fixFirstRunResolution);
            SaveBool("Stability", "Remove120FPSCap",              gCfg.remove120FpsCap);
            SaveBool("Stability", "FixOnlineProbeStall",          gCfg.fixOnlineProbeStall);
            SaveBool("Stability", "FixFileLoadCoreSpin",          gCfg.fixFileLoadCoreSpin);
            SaveBool("Stability", "FixFogSlicing",                gCfg.fixFogSlicing);
            SaveBool("Stability", "FixFileTimestampUpdates",      gCfg.fixFileTimestampUpdates);
            SaveBool("Stability", "FixAudioFileOpen",             gCfg.fixAudioFileOpen);
            SaveBool("Stability", "FixLargeFileSizes",            gCfg.fixLargeFileSizes);
            SaveBool("Stability", "FixContactListOverflow",       gCfg.fixContactListOverflow);
            SaveBool("Stability", "FixVRAMReporting",             gCfg.fixVramReporting);
            SaveBool("Stability", "FixScaleformTimerOverflow",    gCfg.fixScaleformTimerOverflow);
            SaveBool("Stability", "FixFrameCountedActivityTimer", gCfg.fixFrameCountedActivityTimer);

            SaveBool("Graphics", "DisableDOF",                    gCfg.disableDof);
            SaveBool("Graphics", "DisableCutsceneDOF",            gCfg.disableCutsceneDof);
            SaveBool("Graphics", "RestoreOriginalFogAndNeon",     gCfg.restoreOriginalFogAndNeon);
            SaveBool("Graphics", "RestoreOriginalEyeReflections", gCfg.restoreOriginalEyeReflections);
            SaveBool("Graphics", "ImproveSphericalReflections",   gCfg.improveSphericalReflections);
            SaveInt ("Graphics", "SphericalReflectionWidth",      gCfg.sphericalReflectionWidth);
            SaveBool("Graphics", "FixPedestrianDensity",          gCfg.fixPedestrianDensity);
            SaveBool("Graphics", "FixHighFPSAverages",            gCfg.fixHighFpsAverages);

            SaveInt ("TextureFiltering", "AnisotropicFiltering",      gCfg.anisotropicFiltering);
            SaveBool("TextureFiltering", "ForceAnisotropicFiltering", gCfg.forceAnisotropicFiltering);

            SaveBool("Tonemapping", "AgX",         gCfg.agx);
            SaveStr ("Tonemapping", "AgXLook",     gCfg.agxLook == 0 ? "Neutral" : "MediumHigh");
            SaveInt ("Tonemapping", "AgXStrength", gCfg.agxStrength);
            SaveInt ("Tonemapping", "AgXExposure", gCfg.agxExposure);

            SaveBool("Display", "CustomFrameLimiter",    gCfg.customFrameLimiter);
            SaveInt ("Display", "CustomFrameLimiterFPS", gCfg.customFrameLimiterFps);
            SaveBool("Display", "UseMaximumRefreshRate", gCfg.useMaximumRefreshRate);
            SaveInt ("Display", "TimeStepSmoothing",     gCfg.timeStepSmoothing);
            SaveBool("Display", "SmaaUiLabel",           gCfg.smaaUiLabel);

            SaveBool("Cutscenes", "FixCutsceneFPS",       gCfg.fixCutsceneFps);
            SaveInt ("Cutscenes", "CutsceneFPS",          gCfg.cutsceneFps);
            SaveBool("Cutscenes", "FixCutsceneZeroDT",    gCfg.fixCutsceneZeroDt);
            SaveBool("Cutscenes", "FixCutsceneSceneTime", gCfg.fixCutsceneSceneTime);

            SaveBool("Input", "ForceRawMouseInput",         gCfg.forceRawMouseInput);
            SaveBool("Input", "DisableCameraSmoothing",     gCfg.disableCameraSmoothing);
            SaveInt ("Input", "LeftStickDeadzone",          gCfg.leftStickDeadzone);
            SaveInt ("Input", "RightStickDeadzone",         gCfg.rightStickDeadzone);
            SaveBool("Input", "SpeedRumble",                gCfg.speedRumble);
            SaveInt ("Input", "SpeedRumbleStartKmh",        gCfg.speedRumbleStartKmh);
            SaveInt ("Input", "SpeedRumbleFullKmh",         gCfg.speedRumbleFullKmh);
            SaveInt ("Input", "SpeedRumbleStrengthPercent", gCfg.speedRumbleStrengthPercent);

            SaveBool("Gameplay", "DisableDrivebySlowMo",     gCfg.disableDrivebySlowMo);
            SaveBool("Gameplay", "DisableStuntSlowMo",       gCfg.disableStuntSlowMo);
            SaveBool("Gameplay", "GTAVITimeClock",           gCfg.gtaViTimeClock);
            SaveInt ("Gameplay", "GTAVITimeClockDayMinutes", gCfg.gtaViTimeClockDayMinutes);
            SaveBool("Gameplay", "HideCopRadarIcons",        gCfg.hideCopRadarIcons);
            SaveBool("Gameplay", "DynamicRadar",             gCfg.dynamicRadar);
        }

        // =====================================================================
        // Native Mod Manager Settings Provider (modmenu.hh)
        // =====================================================================
        template <size_t N>
        static int FindNearestPresetIndex(const int (&vals)[N], int cur)
        {
            int bestIdx = 0;
            int bestDist = std::abs(vals[0] - cur);
            for (size_t i = 1; i < N; ++i) {
                int d = std::abs(vals[i] - cur);
                if (d < bestDist) {
                    bestDist = d;
                    bestIdx = static_cast<int>(i);
                }
            }
            return bestIdx;
        }

        static void RegisterSpatchModSettings()
        {
            ModSettingsProvider provider;
            provider.modId       = "spatch";
            provider.displayName = "SPatch QoL & Engine Fixes";
            provider.pageTitle   = "SPATCH SETTINGS";
            provider.summary     = "Native SPatch 2.0.3 engine fixes, AgX tonemapping, filtering, input, cutscene & QoL tweaks.";
            provider.isEnabled   = []() { return gCfg.enabled; };

            provider.buildItems = [](std::vector<ModSettingItem>& out) {
                auto addToggle = [&](const char* label, const char* desc,
                                     bool* field, const char* sec, const char* key,
                                     std::function<void()> onChange = nullptr) {
                    ModSettingItem it;
                    it.label       = label;
                    it.description = desc;
                    it.kind        = ModSettingKind::Toggle;
                    it.getBool     = [field]() { return *field; };
                    it.setBool     = [field, sec, key, onChange](bool v) {
                        *field = v;
                        SaveBool(sec, key, v);
                        if (onChange) onChange();
                    };
                    out.push_back(std::move(it));
                };

                // Master switch
                addToggle("SPatch Master Switch",
                          "Master toggle for all SPatch 2.0.3 fixes and features.",
                          &gCfg.enabled, "SPatch", "Enabled", []() {
                              SyncAllBytePatches();
                              gAgxNeedsCompile.store(true, std::memory_order_release);
                          });

                // ---- Tonemapping (AgX) ----
                addToggle("AgX Tonemapping",
                          "Replaces stock tonemapper with AgX filmic curve (live toggle).",
                          &gCfg.agx, "Tonemapping", "AgX", []() {
                              gAgxNeedsCompile.store(true, std::memory_order_release);
                          });

                {
                    ModSettingItem it;
                    it.label       = "AgX Look";
                    it.description = "Neutral (soft) or MediumHigh (richer contrast) AgX look (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "NEUTRAL", "MEDIUM HIGH" };
                    it.getIndex    = []() { return gCfg.agxLook == 0 ? 0 : 1; };
                    it.setIndex    = [](int idx) {
                        gCfg.agxLook = (idx == 0) ? 0 : 1;
                        SaveStr("Tonemapping", "AgXLook", gCfg.agxLook == 0 ? "Neutral" : "MediumHigh");
                        gAgxNeedsCompile.store(true, std::memory_order_release);
                    };
                    out.push_back(std::move(it));
                }

                {
                    static constexpr int kVals[] = { 0, 25, 50, 75, 100 };
                    ModSettingItem it;
                    it.label       = "AgX Strength";
                    it.description = "Blend amount between stock tonemapping and AgX (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "0%", "25%", "50%", "75%", "100%" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.agxStrength); };
                    it.setIndex    = [](int idx) {
                        gCfg.agxStrength = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Tonemapping", "AgXStrength", gCfg.agxStrength);
                        gAgxNeedsCompile.store(true, std::memory_order_release);
                    };
                    out.push_back(std::move(it));
                }

                {
                    static constexpr int kVals[] = { 50, 75, 85, 95, 100, 105, 115, 125, 150, 200 };
                    ModSettingItem it;
                    it.label       = "AgX Exposure";
                    it.description = "AgX pre-curve exposure scale percentage (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "50%", "75%", "85%", "95%", "100%", "105%", "115%", "125%", "150%", "200%" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.agxExposure); };
                    it.setIndex    = [](int idx) {
                        gCfg.agxExposure = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Tonemapping", "AgXExposure", gCfg.agxExposure);
                        gAgxNeedsCompile.store(true, std::memory_order_release);
                    };
                    out.push_back(std::move(it));
                }

                // ---- Graphics & Texture Filtering ----
                addToggle("Disable Depth of Field",
                          "Removes always-on distance DOF blur during gameplay (live).",
                          &gCfg.disableDof, "Graphics", "DisableDOF");
                addToggle("Disable Cutscene DOF",
                          "Removes depth of field blur during cutscenes (live).",
                          &gCfg.disableCutsceneDof, "Graphics", "DisableCutsceneDOF");
                addToggle("Restore Original Fog & Neon",
                          "Restores OG fog values and neon glow instead of DE volumetric fog (live).",
                          &gCfg.restoreOriginalFogAndNeon, "Graphics", "RestoreOriginalFogAndNeon");
                addToggle("Restore Eye Reflections",
                          "Restores missing iris reflection textures on DE character eyes (Restart).",
                          &gCfg.restoreOriginalEyeReflections, "Graphics", "RestoreOriginalEyeReflections");
                addToggle("Improve Spherical Reflections",
                          "Raises car/surface spherical reflection map resolution (Restart).",
                          &gCfg.improveSphericalReflections, "Graphics", "ImproveSphericalReflections",
                          []() { SyncSphericalPatch(); });

                {
                    static constexpr int kVals[] = { 0, 1280, 1920, 2560, 3840, 4096 };
                    ModSettingItem it;
                    it.label       = "Spherical Reflection Width";
                    it.description = "Reflection map width; AUTO matches display width (Restart).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "AUTO", "1280", "1920", "2560", "3840", "4096" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.sphericalReflectionWidth); };
                    it.setIndex    = [](int idx) {
                        gCfg.sphericalReflectionWidth = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Graphics", "SphericalReflectionWidth", gCfg.sphericalReflectionWidth);
                        SyncSphericalPatch();
                    };
                    out.push_back(std::move(it));
                }

                {
                    static constexpr int kVals[] = { -1, 4, 8, 16 };
                    ModSettingItem it;
                    it.label       = "Anisotropic Filtering";
                    it.description = "Overrides engine max anisotropy level (Restart for full cache).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "GAME DEFAULT", "4X", "8X", "16X" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.anisotropicFiltering); };
                    it.setIndex    = [](int idx) {
                        gCfg.anisotropicFiltering = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("TextureFiltering", "AnisotropicFiltering", gCfg.anisotropicFiltering);
                    };
                    out.push_back(std::move(it));
                }

                addToggle("Force Anisotropic Filtering",
                          "Upgrades trilinear samplers to anisotropic filtering (Restart).",
                          &gCfg.forceAnisotropicFiltering, "TextureFiltering", "ForceAnisotropicFiltering",
                          []() { SyncAllBytePatches(); });

                addToggle("Fix Pedestrian Density",
                          "Locks crowd spawn throttle to 30Hz cadence at high FPS (live).",
                          &gCfg.fixPedestrianDensity, "Graphics", "FixPedestrianDensity");
                addToggle("Fix High FPS Averages",
                          "Prevents camera/vehicle rolling average windows shrinking at high FPS (live).",
                          &gCfg.fixHighFpsAverages, "Graphics", "FixHighFPSAverages");

                // ---- Display & Frame Limiter ----
                addToggle("Custom Frame Limiter",
                          "RTSS-style QPC busy-wait frame pacing in Present (live).",
                          &gCfg.customFrameLimiter, "Display", "CustomFrameLimiter",
                          []() { gNextFrameTick = 0; });

                {
                    static constexpr int kVals[] = { 0, 30, 40, 45, 60, 75, 90, 100, 120, 144, 165, 240 };
                    ModSettingItem it;
                    it.label       = "Frame Limiter FPS";
                    it.description = "Target FPS for Custom Frame Limiter; OFF disables cap (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "OFF", "30", "40", "45", "60", "75", "90", "100", "120", "144", "165", "240" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.customFrameLimiterFps); };
                    it.setIndex    = [](int idx) {
                        gCfg.customFrameLimiterFps = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Display", "CustomFrameLimiterFPS", gCfg.customFrameLimiterFps);
                        gNextFrameTick = 0;
                    };
                    out.push_back(std::move(it));
                }

                addToggle("Remove 120 FPS Cap",
                          "Removes hidden 120 FPS wait when in-game FPS limiter is off (live).",
                          &gCfg.remove120FpsCap, "Stability", "Remove120FPSCap",
                          []() { SyncAllBytePatches(); });
                addToggle("Use Maximum Refresh Rate",
                          "Sets DisplaySettings.xml to monitor's highest refresh rate (Restart).",
                          &gCfg.useMaximumRefreshRate, "Display", "UseMaximumRefreshRate",
                          []() { ApplyDisplaySettingsXml(); });

                {
                    ModSettingItem it;
                    it.label       = "Time Step Smoothing";
                    it.description = "Updates TimeStepSmoothingFrames in DisplaySettings.xml (Restart).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "KEEP GAME", "OFF", "ON" };
                    it.getIndex    = []() { return ClampInt(gCfg.timeStepSmoothing + 1, 0, 2); };
                    it.setIndex    = [](int idx) {
                        gCfg.timeStepSmoothing = ClampInt(idx, 0, 2) - 1;
                        SaveInt("Display", "TimeStepSmoothing", gCfg.timeStepSmoothing);
                        ApplyDisplaySettingsXml();
                    };
                    out.push_back(std::move(it));
                }

                addToggle("SMAA UI Label Override",
                          "Replaces FXAA text with SMAA in menus in-memory (live).",
                          &gCfg.smaaUiLabel, "Display", "SmaaUiLabel");

                // ---- Cutscenes ----
                addToggle("Fix Cutscene FPS",
                          "Stabilizes cutscene frame cadence above 30 FPS (live).",
                          &gCfg.fixCutsceneFps, "Cutscenes", "FixCutsceneFPS");
                addToggle("Fix Cutscene Zero DT",
                          "Repairs zero-length cutscene delta-time frames (live).",
                          &gCfg.fixCutsceneZeroDt, "Cutscenes", "FixCutsceneZeroDT");
                addToggle("Fix Cutscene Scene Time",
                          "Smooths stepped cutscene timeline playback (live).",
                          &gCfg.fixCutsceneSceneTime, "Cutscenes", "FixCutsceneSceneTime");

                // ---- Input ----
                addToggle("Force Raw Mouse Input",
                          "Enables engine's direct raw mouse input path (live).",
                          &gCfg.forceRawMouseInput, "Input", "ForceRawMouseInput",
                          []() { SyncAllBytePatches(); });
                addToggle("Disable Camera Smoothing",
                          "Removes sluggish mouse camera drift without affecting gamepads (live).",
                          &gCfg.disableCameraSmoothing, "Input", "DisableCameraSmoothing",
                          []() { SyncAllBytePatches(); });

                {
                    static constexpr int kVals[] = { -1, 0, 5, 10, 15, 20, 25, 30 };
                    ModSettingItem it;
                    it.label       = "Left Stick Deadzone";
                    it.description = "Controller left stick deadzone percentage (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "GAME DEFAULT", "0%", "5%", "10%", "15%", "20%", "25%", "30%" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.leftStickDeadzone); };
                    it.setIndex    = [](int idx) {
                        gCfg.leftStickDeadzone = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Input", "LeftStickDeadzone", gCfg.leftStickDeadzone);
                        SyncDeadzonePatch();
                    };
                    out.push_back(std::move(it));
                }

                {
                    static constexpr int kVals[] = { -1, 0, 5, 10, 15, 20, 25, 30 };
                    ModSettingItem it;
                    it.label       = "Right Stick Deadzone";
                    it.description = "Controller right stick deadzone percentage (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "GAME DEFAULT", "0%", "5%", "10%", "15%", "20%", "25%", "30%" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.rightStickDeadzone); };
                    it.setIndex    = [](int idx) {
                        gCfg.rightStickDeadzone = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Input", "RightStickDeadzone", gCfg.rightStickDeadzone);
                        SyncDeadzonePatch();
                    };
                    out.push_back(std::move(it));
                }

                addToggle("Speed Rumble",
                          "Subtle controller rumble scaling with vehicle speed (live).",
                          &gCfg.speedRumble, "Input", "SpeedRumble");

                {
                    static constexpr int kVals[] = { 1, 5, 10, 20, 35, 50, 75, 100 };
                    ModSettingItem it;
                    it.label       = "Speed Rumble Strength";
                    it.description = "Maximum motor strength percentage at full speed (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "1%", "5%", "10%", "20%", "35%", "50%", "75%", "100%" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.speedRumbleStrengthPercent); };
                    it.setIndex    = [](int idx) {
                        gCfg.speedRumbleStrengthPercent = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Input", "SpeedRumbleStrengthPercent", gCfg.speedRumbleStrengthPercent);
                    };
                    out.push_back(std::move(it));
                }

                // ---- Gameplay ----
                addToggle("Disable Driveby Slow-Mo",
                          "Disables slow motion when aiming from a vehicle (live).",
                          &gCfg.disableDrivebySlowMo, "Gameplay", "DisableDrivebySlowMo");
                addToggle("Disable Stunt Slow-Mo",
                          "Disables slow motion during action hijacks and stunts (live).",
                          &gCfg.disableStuntSlowMo, "Gameplay", "DisableStuntSlowMo");
                addToggle("GTA VI Uniform Day Clock",
                          "Makes day and night pass at one uniform configured length (live).",
                          &gCfg.gtaViTimeClock, "Gameplay", "GTAVITimeClock");

                {
                    static constexpr int kVals[] = { 24, 48, 72, 96, 144, 240, 480, 1440 };
                    ModSettingItem it;
                    it.label       = "Day Cycle Length";
                    it.description = "Real-time minutes per full 24h in-game day (live).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "24 MIN", "48 MIN", "72 MIN", "96 MIN", "144 MIN", "240 MIN", "480 MIN", "24 HRS" };
                    it.getIndex    = []() { return FindNearestPresetIndex(kVals, gCfg.gtaViTimeClockDayMinutes); };
                    it.setIndex    = [](int idx) {
                        gCfg.gtaViTimeClockDayMinutes = kVals[ClampInt(idx, 0, static_cast<int>(_countof(kVals)) - 1)];
                        SaveInt("Gameplay", "GTAVITimeClockDayMinutes", gCfg.gtaViTimeClockDayMinutes);
                    };
                    out.push_back(std::move(it));
                }

                addToggle("Hide Cop Radar Icons",
                          "Hides police patrol markers on the minimap (Restart for active blips).",
                          &gCfg.hideCopRadarIcons, "Gameplay", "HideCopRadarIcons",
                          []() { SyncAllBytePatches(); });
                addToggle("Dynamic Radar",
                          "Hides minimap on foot and shows it automatically inside vehicles (live).",
                          &gCfg.dynamicRadar, "Gameplay", "DynamicRadar");

                // ---- Stability & Engine Fixes ----
                addToggle("Fix Online Probe Stall",
                          "Skips blocking dead online server check on boot/menus (live).",
                          &gCfg.fixOnlineProbeStall, "Stability", "FixOnlineProbeStall",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix File Load Core Spin",
                          "Yields Sleep(1) instead of Sleep(0) while waiting on async I/O (live).",
                          &gCfg.fixFileLoadCoreSpin, "Stability", "FixFileLoadCoreSpin",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix Fog Slicing Crash",
                          "Clamps fog slicing interval to [1..4] to prevent crash (live).",
                          &gCfg.fixFogSlicing, "Stability", "FixFogSlicing");
                addToggle("Fix Scaleform Timer Wrap",
                          "Prevents 64-bit QPC timer overflow in Scaleform UI (live).",
                          &gCfg.fixScaleformTimerOverflow, "Stability", "FixScaleformTimerOverflow",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix Activity Timer FPS",
                          "Converts frame-counted 0.1/frame activity timers to real delta time (live).",
                          &gCfg.fixFrameCountedActivityTimer, "Stability", "FixFrameCountedActivityTimer");
                addToggle("Fix VRAM Reporting (64-bit)",
                          "Reports true 64-bit GPU VRAM above 4 GB on benchmark screen (live).",
                          &gCfg.fixVramReporting, "Stability", "FixVRAMReporting",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix First-Run Resolution",
                          "Fixes typo 1920x1880 default resolution string to 1920x1080 (live).",
                          &gCfg.fixFirstRunResolution, "Stability", "FixFirstRunResolution",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix File Timestamps",
                          "Uses OPEN_ALWAYS so existing file timestamps update cleanly (live).",
                          &gCfg.fixFileTimestampUpdates, "Stability", "FixFileTimestampUpdates",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix Audio File Open",
                          "Checks INVALID_HANDLE_VALUE (-1) instead of NULL on audio open (live).",
                          &gCfg.fixAudioFileOpen, "Stability", "FixAudioFileOpen",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix Large File Sizes (>4GB)",
                          "Combines 64-bit high/low file size correctly (live).",
                          &gCfg.fixLargeFileSizes, "Stability", "FixLargeFileSizes",
                          []() { SyncAllBytePatches(); });
                addToggle("Fix Contact List Overflow",
                          "Prevents buffer overflow on long contact names (live).",
                          &gCfg.fixContactListOverflow, "Stability", "FixContactListOverflow",
                          []() { SyncAllBytePatches(); });
            };

            provider.onResetDefaults = []() {
                gCfg = SpatchConfig{};
                SaveAllConfigToIni();
                SyncAllBytePatches();
                ApplyDisplaySettingsXml();
                gAgxNeedsCompile.store(true, std::memory_order_release);
                gNextFrameTick = 0;
                Log("spatch: reset to SPatch 2.0.3 defaults");
            };

            RegisterModSettingsProvider(std::move(provider));
        }

        static bool HookFunc(const Func& f, void* detour, void** orig)
        {
            void* p = Resolve(f);
            if (!p) {
                Log("spatch: resolve FAILED: %s", f.name);
                return false;
            }
            if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
                Log("spatch: hook FAILED: %s", f.name);
                return false;
            }
            Log("spatch: hooked %s at +0x%llX", f.name,
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p) - Base()));
            return true;
        }
    } // anonymous namespace

    // =========================================================================
    // Public Entry Points
    // =========================================================================
    void InstallSpatch(const std::vector<Mod>& mods)
    {
        if (DetectBuild() != Build::GogCL492282) {
            Log("spatch: skipped (GOG CL492282 required)");
            return;
        }

        const Mod* spatchMod = nullptr;
        for (const auto& m : mods) {
            if (m.id == "spatch") {
                spatchMod = &m;
                break;
            }
        }
        if (spatchMod) {
            GetFullPathNameA((spatchMod->dir + "\\mod.ini").c_str(), MAX_PATH, gIniPath, nullptr);
        } else {
            GetFullPathNameA("sdmod\\mods\\spatch\\mod.ini", MAX_PATH, gIniPath, nullptr);
        }

        LoadConfigFromIni();
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        gQpcFreq = freq.QuadPart;

        // 1. Update DisplaySettings.xml (UseMaximumRefreshRate & TimeStepSmoothing)
        ApplyDisplaySettingsXml();

        // 2. Verify and apply all reversible GOG byte patches
        InitAllBytePatches();
        SyncAllBytePatches();

        // 3. Resolve helper engine functions
        gFnRadarSetVisible = reinterpret_cast<RadarSetVisible_t>(Resolve(kRadarSetVisible));
        gFnIsUiPaused      = reinterpret_cast<IsUiPaused_t>(Resolve(kIsUiPaused));
        gFnIsCharInVehicle = reinterpret_cast<IsCharInVehicle_t>(Resolve(kIsCharacterInVehicle));

        // 4. Install verified MinHooks (all live-check gCfg flags inside detours)
        HookFunc(kFogSlicingSet,        reinterpret_cast<void*>(&HookFogSlicing),        reinterpret_cast<void**>(&gOrigFogSlicing));
        HookFunc(kActivityTimerUpdate,  reinterpret_cast<void*>(&HookActivityTimer),     reinterpret_cast<void**>(&gOrigActivityTimer));
        HookFunc(kDofParameters,        reinterpret_cast<void*>(&HookDofParameters),     reinterpret_cast<void**>(&gOrigDofParams));
        HookFunc(kVolumetricFogSetter,  reinterpret_cast<void*>(&HookVolumetricFog),     reinterpret_cast<void**>(&gOrigVolumetricFog));
        HookFunc(kMaterialOnLoad,       reinterpret_cast<void*>(&HookMaterialOnLoad),    reinterpret_cast<void**>(&gOrigMaterialOnLoad));
        HookFunc(kAnisoWriter,          reinterpret_cast<void*>(&HookAnisoWriter),       reinterpret_cast<void**>(&gOrigAnisoWriter));
        HookFunc(kSamplerBuilder,       reinterpret_cast<void*>(&HookSamplerBuilder),    reinterpret_cast<void**>(&gOrigSamplerBuilder));
        HookFunc(kPedSpawnUpdate,       reinterpret_cast<void*>(&HookPedSpawnUpdate),    reinterpret_cast<void**>(&gOrigPedSpawnUpdate));
        HookFunc(kPedThrottle,          reinterpret_cast<void*>(&HookPedThrottle),       reinterpret_cast<void**>(&gOrigPedThrottle));
        HookFunc(kHighFpsAverages,      reinterpret_cast<void*>(&HookHighFpsAverages),   reinterpret_cast<void**>(&gOrigHighFpsAvg));
        HookFunc(kPresentBuffer,        reinterpret_cast<void*>(&HookPresentBuffer),     reinterpret_cast<void**>(&gOrigPresentBuffer));
        HookFunc(kNisSetPlayTime,       reinterpret_cast<void*>(&HookNisSetPlayTime),    reinterpret_cast<void**>(&gOrigNisSetPlayTime));
        HookFunc(kNisOwnerUpdate,       reinterpret_cast<void*>(&HookNisOwnerUpdate),    reinterpret_cast<void**>(&gOrigNisOwnerUpdate));
        HookFunc(kFrameFlowUpdate,      reinterpret_cast<void*>(&HookFrameFlow),         reinterpret_cast<void**>(&gOrigFrameFlowUpdate));
        HookFunc(kCutsceneFlowOwner,    reinterpret_cast<void*>(&HookCutsceneFlowOwner), reinterpret_cast<void**>(&gOrigCutsceneFlowOwner));
        HookFunc(kTimeDilateApply,      reinterpret_cast<void*>(&HookTimeDilateApply),   reinterpret_cast<void**>(&gOrigTimeDilateApply));
        HookFunc(kTimeOfDayClockUpdate, reinterpret_cast<void*>(&HookTimeOfDayUpdate),   reinterpret_cast<void**>(&gOrigTimeOfDayUpdate));
        HookFunc(kRadarUpdate,          reinterpret_cast<void*>(&HookRadarUpdate),       reinterpret_cast<void**>(&gOrigRadarUpdate));

        // 5. Install XInputSetState IAT hook for SpeedRumble
        InstallXInputIatHook();

        // 6. Register native Scaleform Mod Manager settings page
        RegisterSpatchModSettings();

        gSpatchInstalled = true;
        Log("spatch: native SPatch 2.0.3 active (enabled=%d, agx=%d, af=%d, dofOff=%d, fogNeon=%d, clock=%d/%dm, limiter=%d/%d)",
            gCfg.enabled ? 1 : 0, gCfg.agx ? 1 : 0, gCfg.anisotropicFiltering,
            gCfg.disableDof ? 1 : 0, gCfg.restoreOriginalFogAndNeon ? 1 : 0,
            gCfg.gtaViTimeClock ? 1 : 0, gCfg.gtaViTimeClockDayMinutes,
            gCfg.customFrameLimiter ? 1 : 0, gCfg.customFrameLimiterFps);
    }

    void SpatchFrame()
    {
        if (!gSpatchInstalled) return;
        const uint64_t frameIdx = gGlobalFrameCount.fetch_add(1, std::memory_order_relaxed) + 1;

        // Compute vehicle speed from player world transform for SpeedRumble (zero extra hooks)
        static bool    sHasPrev = false;
        static float   sPrevPos[3]{};
        static int64_t sPrevQpc = 0;
        static float   sSmoothedKmh = 0.0f;

        if (!gCfg.enabled || !gCfg.speedRumble || (gFnIsUiPaused && gFnIsUiPaused())) {
            sHasPrev = false;
            sSmoothedKmh = 0.0f;
            gSpeedRumbleNorm.store(0.0f, std::memory_order_relaxed);
            return;
        }

        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        const bool inVeh = (player && gFnIsCharInVehicle && gFnIsCharInVehicle(player));
        if (!inVeh) {
            sHasPrev = false;
            sSmoothedKmh = 0.0f;
            gSpeedRumbleNorm.store(0.0f, std::memory_order_relaxed);
            return;
        }

        void* xformComp = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(player) + kSimObjectTransform);
        if (!xformComp) {
            sHasPrev = false;
            gSpeedRumbleNorm.store(0.0f, std::memory_order_relaxed);
            return;
        }

        const auto* mat = reinterpret_cast<const qMatrix44*>(reinterpret_cast<uintptr_t>(xformComp) + kTransformWorld);
        const float px = mat->m[3][0];
        const float py = mat->m[3][1];
        const float pz = mat->m[3][2];

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (sHasPrev && gQpcFreq > 0 && now.QuadPart > sPrevQpc) {
            const float dt = static_cast<float>(static_cast<double>(now.QuadPart - sPrevQpc) / static_cast<double>(gQpcFreq));
            if (dt > 0.0005f && dt < 0.25f) {
                const float dx = px - sPrevPos[0];
                const float dy = py - sPrevPos[1];
                const float dz = pz - sPrevPos[2];
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                const float kmh = (dist / dt) * 3.6f;
                if (kmh <= 420.0f) { // reject teleports
                    sSmoothedKmh = sSmoothedKmh * 0.75f + kmh * 0.25f;
                }
            }
        }
        sPrevPos[0] = px; sPrevPos[1] = py; sPrevPos[2] = pz;
        sPrevQpc = now.QuadPart;
        sHasPrev = true;

        const float startKmh = static_cast<float>(gCfg.speedRumbleStartKmh);
        const float fullKmh  = static_cast<float>((std::max)(gCfg.speedRumbleFullKmh, gCfg.speedRumbleStartKmh + 1));
        float factor = 0.0f;
        if (sSmoothedKmh >= fullKmh) {
            factor = 1.0f;
        } else if (sSmoothedKmh > startKmh) {
            factor = (sSmoothedKmh - startKmh) / (fullKmh - startKmh);
        }
        const float strength = factor * (static_cast<float>(ClampInt(gCfg.speedRumbleStrengthPercent, 0, 100)) / 100.0f);
        gSpeedRumbleNorm.store(strength, std::memory_order_relaxed);
        gSpeedRumbleFrame.store(frameIdx, std::memory_order_relaxed);
    }

    void SpatchOnPresent(IDXGISwapChain* chain)
    {
        if (!gSpatchInstalled) return;

        // Fallback AgX hook attachment if Present fires before PresentBuffer
        if (!gAgxHooksInstalled && chain) {
            ID3D11Device* dev = nullptr;
            if (SUCCEEDED(chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) && dev) {
                EnsureAgxHooksAttached(dev);
                dev->Release();
            }
        }

        // RTSS-style QPC CustomFrameLimiter
        const bool active = gCfg.enabled && gCfg.customFrameLimiter && gCfg.customFrameLimiterFps >= 30 && gQpcFreq > 0;
        if (!active) {
            SetHighResTimer(false);
            gNextFrameTick  = 0;
            gLastLimiterFps = 0;
            return;
        }

        SetHighResTimer(true);
        const int fps = ClampInt(gCfg.customFrameLimiterFps, 30, 1000);
        const int64_t targetTicks = static_cast<int64_t>(static_cast<double>(gQpcFreq) / static_cast<double>(fps));
        const int64_t sleepMargin = (gQpcFreq * 25) / 10000; // 2.5 ms sleep margin

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (gNextFrameTick == 0 || gLastLimiterFps != fps || (now.QuadPart - gNextFrameTick) > targetTicks * 2) {
            gNextFrameTick  = now.QuadPart + targetTicks;
            gLastLimiterFps = fps;
            return;
        }

        while (now.QuadPart < gNextFrameTick) {
            const int64_t rem = gNextFrameTick - now.QuadPart;
            if (rem > sleepMargin) {
                Sleep(1);
            } else {
                _mm_pause();
            }
            QueryPerformanceCounter(&now);
        }
        gNextFrameTick += targetTicks;
    }

    const char* SpatchTranslateString(const char* origStr)
    {
        if (!origStr || !gCfg.enabled || !gCfg.smaaUiLabel) return origStr;
        if (!std::strstr(origStr, "FXAA")) return origStr;

        AcquireSRWLockShared(&gStrCacheLock);
        auto it = gStrCache.find(origStr);
        if (it != gStrCache.end()) {
            const char* cached = it->second.c_str();
            ReleaseSRWLockShared(&gStrCacheLock);
            return cached;
        }
        ReleaseSRWLockShared(&gStrCacheLock);

        std::string replaced(origStr);
        size_t pos = 0;
        while ((pos = replaced.find("FXAA", pos)) != std::string::npos) {
            replaced.replace(pos, 4, "SMAA");
            pos += 4;
        }

        AcquireSRWLockExclusive(&gStrCacheLock);
        auto res = gStrCache.emplace(origStr, std::move(replaced));
        const char* out = res.first->second.c_str();
        ReleaseSRWLockExclusive(&gStrCacheLock);
        return out;
    }

    void SpatchOnDamage(void* /*healthComp*/, int /*iDamage*/, void* /*attacker*/)
    {
        // Reserved clean damage tap for future sweat combat-timer integration (zero overhead).
    }
}
