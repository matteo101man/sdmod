// Mod discovery: sdmod\mods\<id>\mod.ini
//
//   [mod]
//   id=mp40
//   name=MP40 (from The Saboteur)
//   archive=mp40.bix                 ; comma separated, relative to the mod dir
//   propertysets=mp40.xml            ; engine-format PropertySet XML, relative to the mod dir
//
//   [weapon.mp40]
//   propertyset=object-physical-weapon-firearm-smg-mp40   ; a set defined in the XML
#include "mods.hh"
#include "log.hh"
#include <windows.h>
#include <cstring>

namespace sdmod
{
    static std::string Ini(const std::string& file, const char* sec, const char* key, const char* def = "")
    {
        std::string value(1024, '\0');
        for (;;) {
            const auto size = static_cast<DWORD>(value.size());
            const auto read = GetPrivateProfileStringA(sec, key, def, value.data(), size, file.c_str());
            if (read < size - 1) {
                value.resize(read);
                return value;
            }
            value.resize(size * 2);
        }
    }

    static std::vector<std::string> Split(const std::string& s, char c)
    {
        std::vector<std::string> out;
        size_t i = 0;
        while (i <= s.size()) {
            size_t j = s.find(c, i);
            if (j == std::string::npos) j = s.size();
            std::string t = s.substr(i, j - i);
            while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(t.begin());
            while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
            if (!t.empty()) out.push_back(t);
            i = j + 1;
        }
        return out;
    }

    // "a\0b\0\0" lists returned by GetPrivateProfileString(NULL...)
    static std::vector<std::string> Multi(const char* p)
    {
        std::vector<std::string> out;
        while (*p) { out.emplace_back(p); p += strlen(p) + 1; }
        return out;
    }

    std::vector<Mod> DiscoverMods()
    {
        std::vector<Mod> mods;
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA("sdmod\\mods\\*", &fd);
        if (h == INVALID_HANDLE_VALUE) {
            Log("no sdmod\\mods directory");
            return mods;
        }
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
            Mod m;
            m.dir = std::string("sdmod\\mods\\") + fd.cFileName;
            char full[MAX_PATH];
            GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
            if (GetFileAttributesA(full) == INVALID_FILE_ATTRIBUTES) {
                Log("skip %s: no mod.ini", m.dir.c_str());
                continue;
            }
            m.id = Ini(full, "mod", "id", fd.cFileName);
            m.name = Ini(full, "mod", "name", m.id.c_str());
            m.description = Ini(full, "mod", "description");
            for (auto& a : Split(Ini(full, "mod", "archive"), ',')) m.archives.push_back(m.dir + "\\" + a);
            for (auto& x : Split(Ini(full, "mod", "propertysets"), ',')) m.propertysets.push_back(m.dir + "\\" + x);
            for (auto& p : Split(Ini(full, "mod", "preload"), ',')) m.preload.push_back(p);

            // [items] key=profile PropertySet name  ->  @ITEM:key@ tokens in the XML
            static char items[16384];
            GetPrivateProfileSectionA("items", items, sizeof(items), full);
            for (auto& line : Multi(items)) {
                size_t eq = line.find('=');
                if (eq == std::string::npos || line[0] == ';') continue;
                ItemDef it;
                it.key = line.substr(0, eq);
                it.profile = line.substr(eq + 1);
                size_t sc = it.profile.find(';');
                if (sc != std::string::npos) it.profile = it.profile.substr(0, sc);
                while (!it.profile.empty() && (it.profile.back() == ' ' || it.profile.back() == '\t')) it.profile.pop_back();
                while (!it.key.empty() && (it.key.back() == ' ' || it.key.back() == '\t')) it.key.pop_back();
                m.items.push_back(it);
            }

            // [icons] key=IconName,PackPath
            static char icons[8192];
            GetPrivateProfileSectionA("icons", icons, sizeof(icons), full);
            for (auto& line : Multi(icons)) {
                size_t eq = line.find('=');
                if (eq == std::string::npos || line[0] == ';') continue;
                auto parts = Split(line.substr(eq + 1), ',');
                std::string key = line.substr(0, eq);
                while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
                for (auto& it : m.items)
                    if (it.key == key && parts.size() >= 2) { it.icon = parts[0]; it.iconPack = parts[1]; }
            }
            // [strings] KEY=text  (localization fallback for keys the stock tables lack)
            static char strs[32768];
            GetPrivateProfileSectionA("strings", strs, sizeof(strs), full);
            for (auto& line : Multi(strs)) {
                size_t eq = line.find('=');
                if (eq == std::string::npos || line[0] == ';') continue;
                std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
                if (!k.empty() && k[0] == '$') k.erase(k.begin());
                m.strings.emplace_back(k, v);
            }

            static char sections[32768];
            GetPrivateProfileStringA(nullptr, nullptr, "", sections, sizeof(sections), full);
            for (auto& sec : Multi(sections)) {
                if (_strnicmp(sec.c_str(), "weapon.", 7) != 0) continue;
                WeaponDef w;
                w.section = sec;
                w.label = Ini(full, sec.c_str(), "label");
                if (w.label.empty()) w.label = sec.substr(7);
                w.propertyset = Ini(full, sec.c_str(), "propertyset");
                if (w.propertyset.empty()) {
                    Log("[%s] %s: needs propertyset=", m.id.c_str(), sec.c_str());
                    continue;
                }
                m.weapons.push_back(std::move(w));
            }
            Log("mod '%s' (%s): %zu archive(s), %zu XML file(s), %zu preload(s), %zu item(s), %zu weapon(s)", m.id.c_str(), m.name.c_str(),
                m.archives.size(), m.propertysets.size(), m.preload.size(), m.items.size(), m.weapons.size());
            mods.push_back(std::move(m));
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        return mods;
    }
}
