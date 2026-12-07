// TrueCrowd database additions (specs/TRUECROWD.md).
//
// A streamed prop/vehicle/character resolves its ResourceList / TextureSetList symbols through
// the TrueCrowd database (Data\Global\TrueCrowd.bin, global at 0x24015E0). The set builder
// (GOG 0x4401D0) searches ComponentEntries[slot] linearly for an entry whose
// TrueCrowdModel::mPathSymbol (entry+0x2C) equals the ResourceList uid, and the matching model's
// mTextureSets for a TrueCrowdTextureSet whose mPathSymbol equals the TextureSetList uid. A new
// resource therefore needs a new 0x60-byte ResourceEntry in that slot.
//
// What this file does, all additive (stock entries keep every value; only their location moves):
//  * mod.ini `[truecrowd]  <mod resource path> = <donor resource path>` (+ optional
//    `[truecrowd:<mod resource path>]` section, see ReadAdds) declares an addition.
//  * Right after the engine has built the database (hook on TrueCrowdDataBaseInventory::Add,
//    GOG 0x4385F0, which runs the in-place constructor 0x437860 and sets 0x24015E0), every slot
//    that holds the donor gets a new entry array on the heap: the stock entries copied (their
//    self-relative qOffset64 fields rebased so they still point at the same strings / LODs /
//    texture sets inside TrueCrowd.bin), followed by the clones. The slot header
//    {u32 count; qOffset64 entries} is repointed (offset first, then count).
//  * A clone is the donor entry with: new mName / mPathSymbol / mPropSetName / mPropSet, no
//    request, no high-resolution resource, its own LOD + model-part arrays (part uid =
//    hash32_upper(part name)) and its own TrueCrowdTextureSet objects (path uid = hash32(path)).
//  * The engine derives a resource's file from mName ("Data\Props_New\%s", by type) in
//    TrueCrowdResource::GetFullPath (GOG 0x43DF10, its only caller is the ResourceRequest
//    constructor 0x442810, buffer 0x30 bytes). That function is hooked: for our resources it
//    returns the mod path (e.g. Data\Mods\MP40\MP40); everything else goes to the original.
//  * If the database already exists when InstallTrueCrowdAdditions runs (late call), the
//    additions are applied immediately and the cached TrueCrowdSets (db+0x8230) and the
//    ObjectResourceManager requests (global 0x24015E8, list at +0x60, resource at request+0x20)
//    that point into a moved array are repointed to the copies.
// Duplicate rule: a slot that already has an entry with the mod uid is left alone (logged).
#include "engine.hh"
#include "log.hh"
#include "mods.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <malloc.h>
#include <string.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <map>

namespace sdmod
{
    namespace
    {
        // void TrueCrowdDataBaseInventory::Add(this, TrueCrowdDataBase* data)
        constexpr Func kTcInventoryAdd = { "TrueCrowdDataBaseInventory::Add", 0, 0x4385F0, "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF" };
        // void TrueCrowdResource::GetFullPath(const TrueCrowdResource*, char* buf, u32 size)
        constexpr Func kTcGetFullPath = { "TrueCrowdResource::GetFullPath", 0, 0x43DF10, "44 8B 49 18 45 8B D0 4C 8B DA 45 85 C9" };
        // u32 GetFileSize(const char* path): bigfile entry size (else loose file); used by the
        // database constructor (0x439840) for mModelSize / mTextureSize
        constexpr Func kGetFileSize = { "GetFileSize(path)", 0, 0x229760, "40 53 48 83 EC 20 4C 8D 44 24 38 48 8D 54 24 40" };
        constexpr uint32_t kTrueCrowdDataBase = 0x24015E0;      // TrueCrowdDataBase*
        constexpr uint32_t kObjectResourceManager = 0x24015E8;  // ObjectResourceManager*

        // TrueCrowdDataBase (SDK objectresourcemanagement/truecrowddatabase.hh, sizeof 0x8240)
        constexpr size_t kDefComponentCount = 0x58;        // TrueCrowdDefinition at +0x58
        constexpr size_t kDefComponents = 0x5C;            // Component {u32 uid; char name[32]} x25
        constexpr size_t kNumComponentEntries = 0x8220;
        constexpr size_t kComponentEntries = 0x8228;       // qOffset64 -> {u32 count; qOffset64 entries} x N
        constexpr size_t kKnownRequests = 0x8230;          // qList<TrueCrowdSet>
        constexpr size_t kEntrySize = 0x60;                // BitFlags128 tags + TrueCrowdModel (0x50)
        // TrueCrowdResource / TrueCrowdModel / TrueCrowdTextureSet offsets (from the resource start)
        constexpr size_t rName = 0x00, rRequest = 0x08, rModelSize = 0x10, rTextureSize = 0x14, rType = 0x18,
                         rPathSymbol = 0x1C, rPropSetName = 0x20, rPropSet = 0x28, rHighRes = 0x30,
                         mNumLODs = 0x38, mNumTextureSets = 0x3A, mLODs = 0x40, mTextureSets = 0x48,
                         tColourTints = 0x38, tParams = 0x40, tNumTints = 0x48, tNumParams = 0x4C, tTintIndex = 0x4E;
        constexpr size_t kTextureSetSize = 0x50, kLODSize = 0x10, kPartSize = 0x10, kParamSize = 0x18;
        constexpr size_t kMaxPath = 0x30; // ResourceRequest file name buffer (request+0xB0)

        struct Override { std::string sampler, texture; std::vector<std::string> placeholders; };
        struct TexSet { std::string path; std::vector<Override> overrides; };
        struct Addition
        {
            std::string mod, path, donor, slot, partPrefix;
            std::vector<std::vector<std::string>> lods; // explicit parts per LOD; empty = derive
            std::vector<TexSet> texsets;
        };

        std::vector<Addition> gAdds;
        std::map<const void*, std::string> gPaths; // our resources -> mod path (GetFullPath)
        SRWLOCK gLock = SRWLOCK_INIT;

        using Add_t = void(__fastcall*)(void*, uint8_t*);
        using GetFullPath_t = void(__fastcall*)(const uint8_t*, char*, uint32_t);
        using GetFileSize_t = uint32_t(__fastcall*)(const char*);
        using FindPropertySet_t = void*(__fastcall*)(const eng::qSymbol&);
        Add_t gAdd;
        GetFullPath_t gGetFullPath;
        GetFileSize_t gGetFileSize;
        FindPropertySet_t gFindPropertySet;

        // qSymbol: CRC-32 (poly 0x04C11DB7, MSB first, seed ~0, no final xor); *_upper hashes the
        // upper-cased string (qSymbolUC: model part uids, texture uids)
        uint32_t TcHash(const char* s, bool upper)
        {
            static uint32_t table[256];
            if (!table[1])
                for (uint32_t i = 0; i < 256; ++i) {
                    uint32_t c = i << 24;
                    for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
                    table[i] = c;
                }
            uint32_t c = 0xFFFFFFFFu;
            for (; *s; ++s) {
                uint8_t b = static_cast<uint8_t>(*s);
                if (upper && b >= 'a' && b <= 'z') b = static_cast<uint8_t>(b - 32);
                c = (c << 8) ^ table[(c >> 24) ^ b];
            }
            return c;
        }
        uint32_t H(const std::string& s) { return TcHash(s.c_str(), false); }
        uint32_t HU(const std::string& s) { return TcHash(s.c_str(), true); }

        template <class T> T& At(void* p, size_t o) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(p) + o); }
        uint8_t* GetOff(void* field)
        {
            int64_t v = *static_cast<int64_t*>(field);
            return v ? static_cast<uint8_t*>(field) + v : nullptr;
        }
        void SetOff(void* field, const void* target)
        {
            *static_cast<int64_t*>(field) = target ? reinterpret_cast<intptr_t>(target) - reinterpret_cast<intptr_t>(field) : 0;
        }
        // copy n bytes from src to dst and keep the qOffset64 fields at `offs` pointing at the same targets
        void CopyRebased(uint8_t* dst, uint8_t* src, size_t n, std::initializer_list<size_t> offs)
        {
            memcpy(dst, src, n);
            for (size_t o : offs) SetOff(dst + o, GetOff(src + o));
        }
        uint8_t* Alloc(size_t n) // never freed: the database keeps pointing at it
        {
            void* p = _aligned_malloc(n ? n : 16, 16);
            if (p) memset(p, 0, n ? n : 16);
            return static_cast<uint8_t*>(p);
        }
        const char* Str(const std::string& s)
        {
            uint8_t* p = Alloc(s.size() + 1);
            if (p) memcpy(p, s.c_str(), s.size() + 1);
            return reinterpret_cast<const char*>(p);
        }

        std::string Trim(std::string s)
        {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
            size_t sc = s.find(';');
            if (sc != std::string::npos) s = s.substr(0, sc);
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
            return s;
        }
        std::vector<std::string> SplitList(const std::string& s)
        {
            std::vector<std::string> out;
            size_t i = 0;
            while (i <= s.size()) {
                size_t j = s.find(',', i);
                if (j == std::string::npos) j = s.size();
                std::string t = Trim(s.substr(i, j - i));
                if (!t.empty()) out.push_back(t);
                i = j + 1;
            }
            return out;
        }
        std::string IniGet(const std::string& file, const std::string& sec, const char* key)
        {
            char buf[2048];
            GetPrivateProfileStringA(sec.c_str(), key, "", buf, sizeof(buf), file.c_str());
            return Trim(buf);
        }
        std::string LastComponent(const std::string& p)
        {
            size_t s = p.find_last_of("\\/");
            return s == std::string::npos ? p : p.substr(s + 1);
        }
        bool StartsWithI(const std::string& s, const std::string& pre)
        {
            return s.size() >= pre.size() && _strnicmp(s.c_str(), pre.c_str(), pre.size()) == 0;
        }
        // stock rule (holds for all 1295 entries + 1579 texture sets of TrueCrowd.bin):
        // "Data\Props_New\SMG45001" -> "TrueCrowd-Props_New-SMG45001"
        std::string PropSetName(const std::string& path)
        {
            std::string p = StartsWithI(path, "Data\\") ? path.substr(5) : path;
            for (auto& c : p) if (c == '\\' || c == '/') c = '-';
            return "TrueCrowd-" + p;
        }

        // mod.ini:
        //   [truecrowd]
        //   Data\Mods\MP40\MP40 = Data\Props_New\SMG45001     ; mod resource = donor resource
        //   [truecrowd:Data\Mods\MP40\MP40]                    ; all keys optional
        //   parts = MP40001_A, MP40001BOLT_A, MP40001CLIP_A     ; LOD0 model parts (lod1=, lod2=, ...)
        //   partprefix = MP40001          ; when parts are derived: donor name prefix -> this
        //   texturesets = Data\Mods\MP40\MP40_ts001             ; default <path>_ts001
        //   override1 = 1, texDiffuse, MP40001_D, DEFAULTDIFFUSE01 ; texset#, sampler, texture, placeholder(s)
        //   slot = PropModel                                     ; default: every slot holding the donor
        void ReadAdds(const std::vector<Mod>& mods)
        {
            for (auto& m : mods) {
                char full[MAX_PATH];
                GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
                static char sec[16384];
                DWORD n = GetPrivateProfileSectionA("truecrowd", sec, sizeof(sec), full);
                if (!n) continue;
                for (const char* p = sec; *p; p += strlen(p) + 1) {
                    std::string line = p;
                    size_t eq = line.find('=');
                    if (line[0] == ';' || eq == std::string::npos) continue;
                    Addition a;
                    a.mod = m.id;
                    a.path = Trim(line.substr(0, eq));
                    a.donor = Trim(line.substr(eq + 1));
                    if (a.path.empty() || a.donor.empty()) continue;
                    if (a.path.size() >= kMaxPath) {
                        Log("[%s] truecrowd %s: path longer than %u chars (engine request buffer); skipped", m.id.c_str(), a.path.c_str(), unsigned(kMaxPath - 1));
                        continue;
                    }
                    std::string os = "truecrowd:" + a.path;
                    a.slot = IniGet(full, os, "slot");
                    a.partPrefix = IniGet(full, os, "partprefix");
                    if (a.partPrefix.empty()) a.partPrefix = LastComponent(a.path);
                    std::string l0 = IniGet(full, os, "parts");
                    if (!l0.empty()) {
                        a.lods.push_back(SplitList(l0));
                        for (int l = 1; l < 8; ++l) {
                            std::string ln = IniGet(full, os, ("lod" + std::to_string(l)).c_str());
                            if (ln.empty()) break;
                            a.lods.push_back(SplitList(ln));
                        }
                    }
                    std::string ts = IniGet(full, os, "texturesets");
                    for (auto& t : (ts.empty() ? std::vector<std::string>{ a.path + "_ts001" } : SplitList(ts))) {
                        if (t.size() >= kMaxPath) { Log("[%s] truecrowd texture set %s: path too long; dropped", m.id.c_str(), t.c_str()); continue; }
                        a.texsets.push_back({ t, {} });
                    }
                    for (int k = 1; k <= 32; ++k) {
                        auto v = SplitList(IniGet(full, os, ("override" + std::to_string(k)).c_str()));
                        if (v.empty()) continue;
                        int ti = atoi(v[0].c_str());
                        if (v.size() < 4 || ti < 1 || ti > static_cast<int>(a.texsets.size())) {
                            Log("[%s] truecrowd %s override%d: need <texset#>,<sampler>,<texture>,<placeholder>[,..]; ignored", m.id.c_str(), a.path.c_str(), k);
                            continue;
                        }
                        Override o{ v[1], v[2], {} };
                        for (size_t i = 3; i < v.size() && i < 6; ++i) o.placeholders.push_back(v[i]);
                        a.texsets[ti - 1].overrides.push_back(o);
                    }
                    Log("[%s] truecrowd: %s (uid %08X) from donor %s (uid %08X), %zu texture set(s), %s parts",
                        m.id.c_str(), a.path.c_str(), H(a.path), a.donor.c_str(), H(a.donor), a.texsets.size(),
                        a.lods.empty() ? "derived" : "explicit");
                    gAdds.push_back(std::move(a));
                }
            }
        }

        void SetSizes(uint8_t* res, const std::string& path)
        {
            if (!gGetFileSize) return;
            uint32_t perm = gGetFileSize((path + ".perm.bin").c_str());
            uint32_t temp = gGetFileSize((path + ".temp.bin").c_str());
            At<uint32_t>(res, rModelSize) = (perm + 0xFFF) & ~0xFFFu;
            At<uint32_t>(res, rTextureSize) = (temp + 0xFFF) & ~0xFFFu;
        }

        // fill the resource header of a clone (model or texture set) from the donor's
        void InitResource(uint8_t* res, const std::string& path)
        {
            SetOff(res + rName, Str(LastComponent(path)));
            At<void*>(res, rRequest) = nullptr;
            At<uint32_t>(res, rPathSymbol) = H(path);
            At<uint32_t>(res, rPropSetName) = H(PropSetName(path));
            At<void*>(res, rPropSet) = gFindPropertySet ? gFindPropertySet(eng::qSymbol{ H(PropSetName(path)) }) : nullptr;
            SetOff(res + rHighRes, nullptr);
            SetSizes(res, path);
            AcquireSRWLockExclusive(&gLock);
            gPaths[res] = path;
            ReleaseSRWLockExclusive(&gLock);
        }

        // donor entry `de` (in the stock array) -> clone written at `ce` (0x60 bytes in the new array)
        bool BuildClone(const Addition& a, uint8_t* de, uint8_t* ce)
        {
            CopyRebased(ce, de, kEntrySize, { 0x10 + rName, 0x10 + rHighRes, 0x10 + mLODs, 0x10 + mTextureSets });
            uint8_t* dm = de + 0x10;
            uint8_t* cm = ce + 0x10;
            const std::string donorShort = LastComponent(a.donor);

            // LODs and model parts
            uint16_t dl = At<uint16_t>(dm, mNumLODs);
            uint8_t* dlods = GetOff(dm + mLODs);
            std::vector<std::vector<std::string>> lods = a.lods;
            if (lods.empty())
                for (uint16_t l = 0; l < dl && dlods; ++l) {
                    uint8_t* L = dlods + l * kLODSize;
                    uint8_t* parts = GetOff(L + 8);
                    std::vector<std::string> names;
                    for (uint32_t j = 0; j < At<uint32_t>(L, 0) && parts; ++j) {
                        const char* pn = reinterpret_cast<const char*>(GetOff(parts + j * kPartSize));
                        std::string n = pn ? pn : "";
                        if (StartsWithI(n, donorShort)) n = a.partPrefix + n.substr(donorShort.size());
                        else Log("  [%s] part %s of donor does not start with %s: kept (stock model uid)", a.mod.c_str(), n.c_str(), donorShort.c_str());
                        names.push_back(n);
                    }
                    lods.push_back(names);
                }
            uint8_t* lodArr = Alloc(lods.size() * kLODSize);
            if (!lodArr) return false;
            for (size_t l = 0; l < lods.size(); ++l) {
                uint8_t* L = lodArr + l * kLODSize;
                uint8_t* DL = (dlods && l < dl) ? dlods + l * kLODSize : (dlods && dl ? dlods : nullptr);
                uint8_t* dparts = DL ? GetOff(DL + 8) : nullptr;
                uint32_t dn = DL ? At<uint32_t>(DL, 0) : 0;
                uint8_t* parts = Alloc(lods[l].size() * kPartSize);
                if (!parts) return false;
                for (size_t j = 0; j < lods[l].size(); ++j) {
                    uint8_t* P = parts + j * kPartSize;
                    uint8_t* DP = (dparts && dn) ? dparts + (j < dn ? j : 0) * kPartSize : nullptr;
                    // optional explicit flags: NAME:isSkinned:morphType (else copied from the donor part)
                    std::string pname = lods[l][j];
                    int fSkin = -1, fMorph = -1;
                    size_t c1 = pname.find(':');
                    if (c1 != std::string::npos) {
                        std::string rest = pname.substr(c1 + 1);
                        pname = pname.substr(0, c1);
                        size_t c2 = rest.find(':');
                        fSkin = atoi(rest.substr(0, c2).c_str());
                        if (c2 != std::string::npos) fMorph = atoi(rest.substr(c2 + 1).c_str());
                    }
                    SetOff(P, Str(pname));
                    At<uint32_t>(P, 8) = HU(pname);
                    At<uint16_t>(P, 12) = fSkin >= 0 ? static_cast<uint16_t>(fSkin) : (DP ? At<uint16_t>(DP, 12) : 0); // mIsSkinned
                    At<int16_t>(P, 14) = fMorph >= 0 ? static_cast<int16_t>(fMorph) : (DP ? At<int16_t>(DP, 14) : 0); // mMorphType
                    Log("  part LOD%zu[%zu] %s uid %08X skinned %u morph %d", l, j, pname.c_str(), HU(pname), At<uint16_t>(P, 12), At<int16_t>(P, 14));
                }
                At<uint32_t>(L, 0) = static_cast<uint32_t>(lods[l].size());
                SetOff(L + 8, parts);
            }
            At<uint16_t>(cm, mNumLODs) = static_cast<uint16_t>(lods.size());
            SetOff(cm + mLODs, lodArr);

            // texture sets
            uint16_t dt = At<uint16_t>(dm, mNumTextureSets);
            uint8_t* dts = GetOff(dm + mTextureSets);
            uint8_t* table = Alloc(a.texsets.size() * 8);
            if (!table) return false;
            for (size_t t = 0; t < a.texsets.size(); ++t) {
                uint8_t* T = Alloc(kTextureSetSize);
                if (!T) return false;
                uint8_t* DT = (dts && dt) ? GetOff(dts + (t < dt ? t : 0) * 8) : nullptr;
                if (DT) CopyRebased(T, DT, kTextureSetSize, { rName, rHighRes, tColourTints, tParams });
                else At<uint32_t>(T, rType) = At<uint32_t>(dm, rType);
                InitResource(T, a.texsets[t].path);
                // colour tints stay the donor's (shared read-only array); overrides are the mod's
                const auto& ov = a.texsets[t].overrides;
                uint8_t* params = ov.empty() ? nullptr : Alloc(ov.size() * kParamSize);
                for (size_t k = 0; k < ov.size() && params; ++k) {
                    uint8_t* Q = params + k * kParamSize;
                    At<uint32_t>(Q, 0) = H(ov[k].sampler);
                    At<uint32_t>(Q, 4) = HU(ov[k].texture);
                    for (size_t z = 0; z < ov[k].placeholders.size(); ++z) At<uint32_t>(Q, 8 + 4 * z) = HU(ov[k].placeholders[z]);
                }
                SetOff(T + tParams, params);
                At<uint16_t>(T, tNumParams) = static_cast<uint16_t>(params ? ov.size() : 0);
                At<uint16_t>(T, tTintIndex) = 0;
                SetOff(table + t * 8, T);
                Log("  texture set %s uid %08X (%u override(s), %u tint(s)) sizes %X/%X", a.texsets[t].path.c_str(), H(a.texsets[t].path),
                    unsigned(At<uint16_t>(T, tNumParams)), At<uint32_t>(T, tNumTints), At<uint32_t>(T, rModelSize), At<uint32_t>(T, rTextureSize));
            }
            At<uint16_t>(cm, mNumTextureSets) = static_cast<uint16_t>(a.texsets.size());
            SetOff(cm + mTextureSets, table);

            InitResource(cm, a.path);
            Log("  model %s uid %08X propset %s%s sizes %X/%X", a.path.c_str(), At<uint32_t>(cm, rPathSymbol), PropSetName(a.path).c_str(),
                At<void*>(cm, rPropSet) ? " (found)" : "", At<uint32_t>(cm, rModelSize), At<uint32_t>(cm, rTextureSize));
            return true;
        }

        uint8_t* FindEntry(uint8_t* entries, uint32_t n, uint32_t uid)
        {
            for (uint32_t i = 0; i < n && entries; ++i)
                if (At<uint32_t>(entries + i * kEntrySize, 0x10 + rPathSymbol) == uid) return entries + i * kEntrySize;
            return nullptr;
        }

        struct Moved { uint8_t* oldArr; uint8_t* newArr; uint32_t n; };

        uint8_t* MapMoved(const std::vector<Moved>& mv, uint8_t* p)
        {
            for (auto& m : mv) {
                if (p < m.oldArr || p >= m.oldArr + size_t(m.n) * kEntrySize) continue;
                size_t d = p - m.oldArr;
                return (d % kEntrySize == 0x10) ? m.newArr + d : p;
            }
            return p;
        }

        // late apply: repoint the engine's existing references to moved entries
        void FixReferences(uint8_t* db, const std::vector<Moved>& mv)
        {
            int sets = 0, reqs = 0;
            uint8_t* head = db + kKnownRequests;
            for (uint8_t* s = At<uint8_t*>(head, 8); s && s != head; s = At<uint8_t*>(s, 8))
                for (int k = 0; k < 16; ++k) {
                    uint8_t* arr = s + 0x30 + k * 0x10; // qArray<TrueCrowdModel*> {u32 size; u32 cap; T** p}
                    uint8_t** p = At<uint8_t**>(arr, 8);
                    for (uint32_t i = 0; p && i < At<uint32_t>(arr, 0); ++i) {
                        uint8_t* q = MapMoved(mv, p[i]);
                        if (q != p[i]) { p[i] = q; ++sets; }
                    }
                }
            uint8_t* mgr = *reinterpret_cast<uint8_t**>(Base() + kObjectResourceManager);
            if (mgr) {
                uint8_t* rh = mgr + 0x60;
                for (uint8_t* r = At<uint8_t*>(rh, 8); r && r != rh; r = At<uint8_t*>(r, 8)) {
                    uint8_t* q = MapMoved(mv, At<uint8_t*>(r, 0x20));
                    if (q != At<uint8_t*>(r, 0x20)) { At<uint8_t*>(r, 0x20) = q; ++reqs; }
                }
            }
            Log("truecrowd: late apply repointed %d cached set file(s) and %d resource request(s)", sets, reqs);
        }

        void Apply(uint8_t* db, bool late)
        {
            if (!db || gAdds.empty()) return;
            uint32_t nslots = At<uint32_t>(db, kNumComponentEntries);
            uint8_t* hdrs = GetOff(db + kComponentEntries);
            uint32_t ncomp = At<uint32_t>(db, kDefComponentCount);
            if (!hdrs || nslots == 0 || nslots > 64) { Log("truecrowd: database %p has no component entries (%u)", db, nslots); return; }
            auto slotName = [&](uint32_t i) -> const char* {
                return i < ncomp && i < 25 ? reinterpret_cast<const char*>(db + kDefComponents + i * 0x24 + 4) : "?";
            };

            // plan: slot -> [(addition, donor entry)]
            std::map<uint32_t, std::vector<std::pair<const Addition*, uint8_t*>>> plan;
            for (auto& a : gAdds) {
                uint32_t uid = H(a.path), duid = H(a.donor);
                bool donorSeen = false;
                for (uint32_t s = 0; s < nslots; ++s) {
                    if (!a.slot.empty() && _stricmp(a.slot.c_str(), slotName(s)) != 0) continue;
                    uint8_t* h = hdrs + s * 0x10;
                    uint8_t* entries = GetOff(h + 8);
                    uint32_t n = At<uint32_t>(h, 0);
                    uint8_t* de = FindEntry(entries, n, duid);
                    if (!de) continue;
                    donorSeen = true;
                    bool dup = FindEntry(entries, n, uid) != nullptr;
                    for (auto& pr : plan[s]) dup = dup || H(pr.first->path) == uid;
                    if (dup) { Log("[%s] truecrowd %s: slot %u (%s) already has uid %08X; not added", a.mod.c_str(), a.path.c_str(), s, slotName(s), uid); continue; }
                    plan[s].push_back({ &a, de });
                }
                if (!donorSeen) Log("[%s] truecrowd %s: donor %s (uid %08X) is in no%s slot; not added", a.mod.c_str(), a.path.c_str(),
                    a.donor.c_str(), duid, a.slot.empty() ? "" : (" '" + a.slot + "'").c_str());
            }

            std::vector<Moved> moved;
            for (auto& sp : plan) {
                if (sp.second.empty()) continue;
                uint32_t s = sp.first;
                uint8_t* h = hdrs + s * 0x10;
                uint8_t* old = GetOff(h + 8);
                uint32_t n = At<uint32_t>(h, 0);
                uint32_t k = static_cast<uint32_t>(sp.second.size());
                uint8_t* arr = Alloc(size_t(n + k) * kEntrySize);
                if (!arr) { Log("truecrowd: out of memory for slot %u", s); continue; }
                for (uint32_t i = 0; i < n; ++i)
                    CopyRebased(arr + i * kEntrySize, old + i * kEntrySize, kEntrySize, { 0x10 + rName, 0x10 + rHighRes, 0x10 + mLODs, 0x10 + mTextureSets });
                uint32_t added = 0;
                for (auto& pr : sp.second) {
                    Log("[%s] truecrowd: slot %u (%s) entry %u = clone of %s (entry %u)", pr.first->mod.c_str(), s, slotName(s), n + added,
                        pr.first->donor.c_str(), unsigned((pr.second - old) / kEntrySize));
                    if (BuildClone(*pr.first, pr.second, arr + size_t(n + added) * kEntrySize)) ++added;
                    else Log("  clone failed (out of memory)");
                }
                // offset first: a reader seeing the new array with the old count still sees stock entries
                SetOff(h + 8, arr);
                MemoryBarrier();
                At<uint32_t>(h, 0) = n + added;
                moved.push_back({ old, arr, n });
                Log("truecrowd: slot %u (%s) %u -> %u entries (array %p, stock entries moved from %p)", s, slotName(s), n, n + added, arr, old);
            }
            if (late && !moved.empty()) FixReferences(db, moved);
        }

        void __fastcall HookAdd(void* inventory, uint8_t* data)
        {
            gAdd(inventory, data);
            Log("truecrowd: database %p loaded", data);
            Apply(data, false);
        }

        void __fastcall HookGetFullPath(const uint8_t* res, char* buf, uint32_t size)
        {
            std::string path;
            AcquireSRWLockShared(&gLock);
            auto it = gPaths.find(res);
            if (it != gPaths.end()) path = it->second;
            ReleaseSRWLockShared(&gLock);
            if (path.empty()) { gGetFullPath(res, buf, size); return; }
            if (buf && size) _snprintf_s(buf, size, _TRUNCATE, "%s", path.c_str());
            // the request reads mModelSize/mTextureSize when it starts streaming; refresh in case
            // the mod archive was mounted after the clone was built
            if (!At<uint32_t>(const_cast<uint8_t*>(res), rModelSize) && !At<uint32_t>(const_cast<uint8_t*>(res), rTextureSize))
                SetSizes(const_cast<uint8_t*>(res), path);
            Log("truecrowd: request for %s (resource %p)", path.c_str(), res);
        }
    }

    // Call once after MH_Initialize, ideally before the game reaches InitGameSystems (where
    // Data\Global\TrueCrowd.bin is loaded synchronously, GOG 0x421FB2). Called later (e.g. at the
    // content registration point) the additions are applied at once and existing references fixed.
    void InstallTrueCrowdAdditions(const std::vector<Mod>& mods)
    {
        ReadAdds(mods);
        if (gAdds.empty()) return;
        gGetFileSize = reinterpret_cast<GetFileSize_t>(Resolve(kGetFileSize));
        gFindPropertySet = reinterpret_cast<FindPropertySet_t>(Resolve(eng::FindPropertySet));
        void* fp = Resolve(kTcGetFullPath);
        if (!fp || MH_CreateHook(fp, reinterpret_cast<void*>(&HookGetFullPath), reinterpret_cast<void**>(&gGetFullPath)) != MH_OK || MH_EnableHook(fp) != MH_OK) {
            Log("truecrowd: cannot hook %s; additions disabled", kTcGetFullPath.name);
            gAdds.clear();
            return;
        }
        Log("hooked %s", kTcGetFullPath.name);
        uint8_t* db = *reinterpret_cast<uint8_t**>(Base() + kTrueCrowdDataBase);
        void* ap = Resolve(kTcInventoryAdd);
        if (ap && MH_CreateHook(ap, reinterpret_cast<void*>(&HookAdd), reinterpret_cast<void**>(&gAdd)) == MH_OK && MH_EnableHook(ap) == MH_OK)
            Log("hooked %s (additions applied on every database load)", kTcInventoryAdd.name);
        else
            Log("truecrowd: cannot hook %s; additions only applied now", kTcInventoryAdd.name);
        if (db) {
            Log("truecrowd: database %p already loaded; applying late", db);
            Apply(db, true);
        }
    }
}
