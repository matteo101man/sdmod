#pragma once
// sdmod\sdmod.ini [debug]: per-feature switches (default on) for bisecting problems.
#include <vector>
#include "mods.hh"
namespace sdmod
{
    struct Config
    {
        bool mount = true, preload = true, xml = true, weapons = true, items = true,
             profiles = true, icons = true, strings = true, spawn = true;
    };
    extern Config gConfig;
    void LoadConfig();
    void InstallCrashLogger();
    void InstallEngineLog(); // after MH_Initialize
    void InstallTrueCrowdGuard(); // tcguard.cc
    void InstallTrueCrowdAdditions(const std::vector<Mod>& mods); // tcdb.cc
    void InstallFastBoot();  // [boot] skip_intro / autoload / autoload_slot (fastboot.cc)
}
