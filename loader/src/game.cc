#include "game.hh"
#include "log.hh"
#include <string.h>
#include <stdlib.h>

namespace sdmod
{
    static Build gBuild = Build::Unknown;

    uintptr_t Base() { return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)); }

    Build DetectBuild()
    {
        auto base = Base();
        auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        uint32_t ts = nt->FileHeader.TimeDateStamp;
        // GOG CL492282: PE timestamp 0x543D6BB0, export directory at 0x201D660.
        uint32_t exp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
        if (ts == 0x543D6BB0 && exp == 0x201D660) {
            gBuild = Build::GogCL492282;
        }
        // Steam v1.0: SDmodding SDK::IsValidExecutable (export name RVA stored at 0x201D59C).
        else if (exp == 0x201D590 && *reinterpret_cast<uint32_t*>(base + 0x201D59C) == 0x201E094) {
            gBuild = Build::Steam10;
        }
        Log("exe timestamp %08X export dir %08X -> build %s", ts, exp, BuildName(gBuild));
        return gBuild;
    }

    const char* BuildName(Build b)
    {
        switch (b) {
        case Build::Steam10: return "Steam v1.0";
        case Build::GogCL492282: return "GOG CL492282";
        default: return "unknown";
        }
    }

    static bool BytesMatch(const uint8_t* p, const char* hex)
    {
        while (hex && *hex) {
            while (*hex == ' ') ++hex;
            if (!*hex) break;
            if (hex[0] == '?') { ++p; hex += (hex[1] == '?') ? 2 : 1; continue; }
            char b[3] = { hex[0], hex[1], 0 };
            if (static_cast<uint8_t>(strtoul(b, nullptr, 16)) != *p) return false;
            ++p; hex += 2;
        }
        return true;
    }

    void* Resolve(const Func& f)
    {
        uint32_t rva = 0;
        if (gBuild == Build::Steam10) rva = f.steam;
        if (gBuild == Build::GogCL492282) rva = f.gog;
        if (!rva) {
            Log("unmapped for this build: %s", f.name);
            return nullptr;
        }
        auto p = reinterpret_cast<uint8_t*>(Base() + rva);
        if (gBuild == Build::GogCL492282 && f.gog_bytes && !BytesMatch(p, f.gog_bytes)) {
            Log("prologue mismatch at %08X for %s; feature disabled", rva, f.name);
            return nullptr;
        }
        return p;
    }
}
