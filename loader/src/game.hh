// sdmod loader — build detection and engine addresses.
//
// Each engine function is named once with its Steam v1.0 RVA (the SDmodding SDK's numbers) and
// its GOG CL492282 RVA (scripts/common_delta.py + dis.py evidence, see addr/GOG_MAP.md).
// An address of 0 means "not mapped for this build": the feature that needs it stays off.
#pragma once
#include <windows.h>
#include <stdint.h>

namespace sdmod
{
    enum class Build { Unknown, Steam10, GogCL492282 };

    struct Func
    {
        const char* name;
        uint32_t steam;
        uint32_t gog;
        // first bytes expected at the GOG address (prologue check before hooking); may be empty
        const char* gog_bytes;
    };

    // Verified by this project (2026-11-29). The rest of the table lives in addr_gog.hh.
    inline constexpr Func kGetFileInfoFromBigFile = { "BigFileSystem::GetFileInfoFromBigFile", 0x229890, 0x2299E0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57" };
    inline constexpr Func kReadEntireFile = { "StreamFileWrapper::ReadEntireFile", 0x22C7F0, 0x22C940, "48 8B C4 44 89 48 20 57 41 54 41 55 41 56 41 57" };

    Build DetectBuild();
    const char* BuildName(Build b);
    // Resolve a Func for the running build; nullptr when unmapped or the prologue check fails.
    void* Resolve(const Func& f);
    uintptr_t Base();
}
