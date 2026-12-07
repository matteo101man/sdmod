// sdmod loader: a dinput8.dll proxy (the game imports DINPUT8.dll, like LotusPatch uses).
//
// Boot: forward DirectInput8Create to the system dinput8 -> detect the exe build -> discover
// sdmod\mods\*\mod.ini -> install hooks (archive mount, content registration) -> chain-load
// sdmod\plugins\*.dll (LotusPatch/SDK-style plugins keep working next to us).
#include <windows.h>
#include <string>
#include "game.hh"
#include "log.hh"
#include "mods.hh"
#include "hooks.hh"
#include "config.hh"

static HMODULE gRealDinput8;
using DirectInput8Create_t = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
static DirectInput8Create_t gRealCreate;

extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID* out, LPUNKNOWN outer)
{
    if (!gRealCreate) {
        char sys[MAX_PATH];
        GetSystemDirectoryA(sys, MAX_PATH);
        std::string p = std::string(sys) + "\\dinput8.dll";
        gRealDinput8 = LoadLibraryA(p.c_str());
        if (gRealDinput8) gRealCreate = reinterpret_cast<DirectInput8Create_t>(GetProcAddress(gRealDinput8, "DirectInput8Create"));
    }
    return gRealCreate ? gRealCreate(inst, ver, riid, out, outer) : E_FAIL;
}

static void LoadPlugins()
{
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("sdmod\\plugins\\*.dll", &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string p = std::string("sdmod\\plugins\\") + fd.cFileName;
        HMODULE m = LoadLibraryA(p.c_str());
        sdmod::Log("plugin %s: %s", p.c_str(), m ? "loaded" : "FAILED");
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);

    // work relative to the game directory (FileRedirector does the same)
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string dir(exe);
    dir = dir.substr(0, dir.find_last_of("\\/"));
    SetCurrentDirectoryA(dir.c_str());
    CreateDirectoryA("sdmod", nullptr);
    sdmod::LogOpen("sdmod\\sdmod.log");
    sdmod::Log("sdmod loader 0.2 in %s", dir.c_str());
    sdmod::InstallCrashLogger();
    sdmod::LoadConfig();

    if (sdmod::DetectBuild() == sdmod::Build::Unknown) {
        sdmod::Log("unsupported sdhdship.exe; mods disabled (proxy still forwards DirectInput)");
        return TRUE;
    }
    sdmod::InstallHooks(sdmod::DiscoverMods());
    LoadPlugins();
    return TRUE;
}
