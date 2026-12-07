#pragma once
#include <cstdint>

namespace sdmod::emfmt
{
    static constexpr char kMagic[4] = { 'S', 'D', 'E', 'M' };
    static constexpr uint32_t kVersion = 2;
    static constexpr uint32_t kMaxClips = 256;
    static constexpr uint32_t kMaxFrames = 900;
    static constexpr uint32_t kMaxBones = 96;

    enum ClipFlags : uint32_t
    {
        kClipPaired   = 1u << 0, // Part of a synchronized _att / _vic pair sharing a world sync origin
        kClipVictim   = 1u << 1, // Victim / target side of a paired clip
        kClipAirborne = 1u << 2, // Airborne clip (skip floor-height clamping on Bip01 Z)
    };

    // File header (12 bytes): little-endian <4sII
    struct FileHeader
    {
        char magic[4];        // "SDEM"
        uint32_t version;     // 2
        uint32_t numClips;
    };
    static_assert(sizeof(FileHeader) == 12, "FileHeader must be 12 bytes");

    // Per-clip header (64 bytes): little-endian <40sfIIIff
    // Followed immediately by:
    //   uint32_t   boneHashes[numBones]             (SD uppercase CRC32, poly 0x04C11DB7, seed 0xFFFFFFFF)
    //   TrajSample traj[numFrames]                  (per-frame root trajectory in SD runtime coords)
    //   BoneSample samples[numFrames * numBones]    (row-major [frame * numBones + bone])
    struct ClipHeader
    {
        char name[40];        // ASCII clip name, null-padded
        float fps;            // Playback rate (typically 30.0f)
        uint32_t numFrames;
        uint32_t numBones;
        uint32_t flags;       // ClipFlags bitmask
        float impactNorm;     // Normalized phase [0..1] of primary hit/slam impact (0 if unused)
        float cancelNorm;     // Normalized phase [0..1] when combo/recovery cancel opens
    };
    static_assert(sizeof(ClipHeader) == 64, "ClipHeader must be 64 bytes");

    // Per-frame root trajectory in SD runtime coordinates (+X forward, +Y left, +Z up, Z=0 floor).
    // For paired clips (_att/_vic), BOTH clips are expressed in the SAME shared sync origin!
    struct TrajSample
    {
        float pos[3];         // x, y, z in metres
        float yaw;            // facing yaw around +Z in radians (0 = +X, +pi/2 = +Y)
    };
    static_assert(sizeof(TrajSample) == 16, "TrajSample must be 16 bytes");

    // Per-bone local transform in SD runtime SkeletalPose space (+X forward, +Y left, +Z up).
    struct BoneSample
    {
        float t[3];           // local translation in metres
        float q[4];           // local unit quaternion (x, y, z, w)
    };
    static_assert(sizeof(BoneSample) == 28, "BoneSample must be 28 bytes");
}
