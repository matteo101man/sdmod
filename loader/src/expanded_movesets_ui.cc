// Native D3D11 OPG Prompt & Grapple Ring Overlay Renderer for Expanded Movesets.
//
// Renders 100% alpha-blended floating OPG HUD visuals directly onto the game's
// main DXGI swapchain without any opaque background box:
//   - Bottom-right floating hud_input_hint prompt strip (Robin Pro Bold + OPG button icons)
//   - Lower-center radial MeterMicrogame grapple clinch ring (ring_outer, ring_arc, ring_glow)
//   - Center-screen impact hitmarker flash (hitmarker)
//
// Zero extra link libraries required: ID3D11Device is acquired from the swapchain
// backbuffer and D3DCompile is dynamically loaded from d3dcompiler_47/46/43.dll.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "expanded_movesets_ui.hh"
#include "game.hh"
#include "log.hh"

#include <windows.h>
#include <d3d11.h>
#include <d3dcommon.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace sdmod
{
    using Microsoft::WRL::ComPtr;

    namespace
    {
        // Verified GOG CL492282 main IDXGISwapChain* global (matches spawnmenu.cc)
        constexpr uintptr_t kMainSwapChainRva = 0x2439B10;

        // =====================================================================
        // Dynamic D3DCompile loader (no d3dcompiler.lib dependency)
        // =====================================================================
        using D3DCompile_t = HRESULT(WINAPI*)(
            LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
            const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude,
            LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
            ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs);

        D3DCompile_t ResolveD3DCompile()
        {
            static D3DCompile_t fn = nullptr;
            static bool attempted = false;
            if (attempted) return fn;
            attempted = true;

            static constexpr const char* kDlls[] = {
                "d3dcompiler_47.dll",
                "d3dcompiler_46.dll",
                "d3dcompiler_43.dll",
            };
            for (const char* dll : kDlls) {
                HMODULE mod = LoadLibraryA(dll);
                if (!mod) continue;
                auto proc = reinterpret_cast<D3DCompile_t>(GetProcAddress(mod, "D3DCompile"));
                if (proc) {
                    fn = proc;
                    Log("expanded_movesets_ui: loaded D3DCompile from %s", dll);
                    return fn;
                }
            }
            Log("expanded_movesets_ui: failed to load D3DCompile from d3dcompiler_47/46/43.dll");
            return nullptr;
        }

        // =====================================================================
        // Inline HLSL Sprite Quad Shader (vs_4_0 + ps_4_0)
        // =====================================================================
        constexpr char kOverlayHlsl[] = R"HLSL(
cbuffer QuadCB : register(b0)
{
    float4 rectNdc; // xy = top-left NDC, zw = width (+X), height (+Y downward)
    float4 uvRect;  // xy = u0, v0; zw = u1, v1
    float4 tint;    // rgba multiplier
    float4 mode;    // x: 0=sprite, 1=radial_arc_cw; y: arcFill (0..1); zw: unused
};

Texture2D    tex0  : register(t0);
SamplerState samp0 : register(s0);

struct VSOut
{
    float4 pos     : SV_POSITION;
    float2 uv      : TEXCOORD0;
    float2 localUv : TEXCOORD1;
};

VSOut vs_main(uint vid : SV_VertexID)
{
    const float2 c[4] = {
        float2(0.0, 0.0),
        float2(1.0, 0.0),
        float2(0.0, 1.0),
        float2(1.0, 1.0)
    };
    float2 k = c[vid];
    VSOut o;
    o.pos     = float4(rectNdc.x + k.x * rectNdc.z, rectNdc.y - k.y * rectNdc.w, 0.0, 1.0);
    o.uv      = lerp(uvRect.xy, uvRect.zw, k);
    o.localUv = k;
    return o;
}

float4 ps_main(VSOut i) : SV_TARGET
{
    float4 col = tex0.Sample(samp0, i.uv) * tint;
    if (mode.x > 0.5)
    {
        float fill = saturate(mode.y);
        if (fill <= 0.001)
        {
            col.a = 0.0;
        }
        else if (fill < 0.999)
        {
            float2 d = i.localUv - float2(0.5, 0.5);
            // Clockwise angle starting at 12 o'clock (0, -1)
            float ang = atan2(d.x, -d.y);
            if (ang < 0.0) ang += 6.28318530718;
            float arcFrac = ang * 0.15915494309;
            float mask = 1.0 - smoothstep(fill - 0.014, fill + 0.014, arcFrac);
            col.a *= mask;
        }
    }
    return col;
}
)HLSL";

        struct QuadCB
        {
            float rectNdc[4];
            float uvRect[4];
            float tint[4];
            float mode[4];
        };
        static_assert(sizeof(QuadCB) == 64, "QuadCB must be 64 bytes");

        // =====================================================================
        // CPU-Side Atlas & Font Assets (loaded once by InitExpandedMovesetsUi)
        // =====================================================================
        struct SpriteRect
        {
            float    u0 = 0.f, v0 = 0.f, u1 = 0.f, v1 = 0.f;
            uint16_t w = 0, h = 0;
        };

        SRWLOCK gAssetLock = SRWLOCK_INIT;
        uint32_t gAtlasW = 0;
        uint32_t gAtlasH = 0;
        uint32_t gAtlasGeneration = 0;
        std::vector<uint8_t> gAtlasPixels;
        std::unordered_map<std::string, SpriteRect> gSprites;
        std::string gFontFamily = "Bahnschrift";
        bool gPrivateFontLoaded = false;

        // =====================================================================
        // Thread-Safe Published UI State
        // =====================================================================
        SRWLOCK gStateLock = SRWLOCK_INIT;
        ExpandedMovesetsUiState gPublishedState{};
        NpcInteractUiSnapshot   gNpcInteractState{};
        bool                    gAssetsInitialized = false;

        // =====================================================================
        // Helpers: File Path & TrueType Font Family Inspection
        // =====================================================================
        bool FileExists(const std::string& path)
        {
            const DWORD attrs = GetFileAttributesA(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
        }

        std::string JoinPath(const char* dir, const char* rel)
        {
            if (!dir || !dir[0]) return std::string(rel);
            std::string s(dir);
            while (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
            s.push_back('\\');
            s.append(rel);
            return s;
        }

        uint16_t ReadBE16(const uint8_t* p)
        {
            return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
        }

        uint32_t ReadBE32(const uint8_t* p)
        {
            return (static_cast<uint32_t>(p[0]) << 24) |
                   (static_cast<uint32_t>(p[1]) << 16) |
                   (static_cast<uint32_t>(p[2]) << 8) |
                   static_cast<uint32_t>(p[3]);
        }

        // Extracts the GDI font family name (NameID 1) from a TrueType/OpenType file.
        std::string ExtractTtfFamilyName(const std::string& path)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f) return {};
            f.seekg(0, std::ios::end);
            const std::streamoff fileSize = f.tellg();
            if (fileSize < 12 || fileSize > 16 * 1024 * 1024) return {};
            f.seekg(0, std::ios::beg);
            std::vector<uint8_t> buf(static_cast<size_t>(fileSize));
            if (!f.read(reinterpret_cast<char*>(buf.data()), fileSize)) return {};

            const uint16_t numTables = ReadBE16(buf.data() + 4);
            if (12u + static_cast<size_t>(numTables) * 16u > buf.size()) return {};

            uint32_t nameOff = 0, nameLen = 0;
            for (uint16_t i = 0; i < numTables; ++i) {
                const uint8_t* rec = buf.data() + 12u + static_cast<size_t>(i) * 16u;
                if (std::memcmp(rec, "name", 4) == 0) {
                    nameOff = ReadBE32(rec + 8);
                    nameLen = ReadBE32(rec + 12);
                    break;
                }
            }
            if (nameLen < 6 || static_cast<size_t>(nameOff) + nameLen > buf.size()) return {};

            const uint8_t* tbl = buf.data() + nameOff;
            const uint16_t count = ReadBE16(tbl + 2);
            const uint16_t strOff = ReadBE16(tbl + 4);
            if (6u + static_cast<size_t>(count) * 12u > nameLen) return {};

            std::string fallbackAscii;
            for (uint16_t i = 0; i < count; ++i) {
                const uint8_t* nr = tbl + 6u + static_cast<size_t>(i) * 12u;
                const uint16_t platformId = ReadBE16(nr + 0);
                const uint16_t nameId     = ReadBE16(nr + 6);
                const uint16_t length     = ReadBE16(nr + 8);
                const uint16_t offset     = ReadBE16(nr + 10);
                if (nameId != 1 || length == 0) continue;
                const size_t pos = static_cast<size_t>(strOff) + offset;
                if (pos + length > nameLen) continue;

                if (platformId == 3 && (length & 1u) == 0) {
                    // Windows UTF-16BE
                    std::string ascii;
                    ascii.reserve(length / 2);
                    for (uint16_t j = 0; j < length; j += 2) {
                        const uint16_t ch = ReadBE16(tbl + pos + j);
                        if (ch >= 0x20 && ch < 0x7F) ascii.push_back(static_cast<char>(ch));
                    }
                    if (!ascii.empty()) return ascii;
                } else if (platformId == 1 && fallbackAscii.empty()) {
                    // Macintosh 8-bit
                    std::string ascii;
                    ascii.reserve(length);
                    for (uint16_t j = 0; j < length; ++j) {
                        const uint8_t ch = tbl[pos + j];
                        if (ch >= 0x20 && ch < 0x7F) ascii.push_back(static_cast<char>(ch));
                    }
                    if (!ascii.empty()) fallbackAscii = ascii;
                }
            }
            return fallbackAscii;
        }

        int CALLBACK CheckFontEnumProc(const LOGFONTA*, const TEXTMETRICA*, DWORD, LPARAM lp)
        {
            *reinterpret_cast<bool*>(lp) = true;
            return 0;
        }

        bool IsGdiFontAvailable(const char* family)
        {
            HDC dc = CreateCompatibleDC(nullptr);
            if (!dc) return false;
            LOGFONTA lf{};
            lf.lfCharSet = DEFAULT_CHARSET;
            std::strncpy(lf.lfFaceName, family, LF_FACESIZE - 1);
            bool found = false;
            EnumFontFamiliesExA(dc, &lf, &CheckFontEnumProc, reinterpret_cast<LPARAM>(&found), 0);
            DeleteDC(dc);
            return found;
        }

        bool LoadSduiAtlasFile(const std::string& path)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f) return false;
            f.seekg(0, std::ios::end);
            const std::streamoff rawSize = f.tellg();
            if (rawSize < static_cast<std::streamoff>(sizeof(sdui::FileHeader))) {
                Log("expanded_movesets_ui: %s too small (%lld bytes)", path.c_str(), static_cast<long long>(rawSize));
                return false;
            }
            f.seekg(0, std::ios::beg);

            sdui::FileHeader hdr{};
            if (!f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr))) return false;
            if (std::memcmp(hdr.magic, sdui::kMagic, 4) != 0) {
                Log("expanded_movesets_ui: %s bad magic", path.c_str());
                return false;
            }
            if (hdr.version != sdui::kVersion) {
                Log("expanded_movesets_ui: %s unsupported version %u", path.c_str(), hdr.version);
                return false;
            }
            if (hdr.atlasW == 0 || hdr.atlasH == 0 || hdr.atlasW > 2048 || hdr.atlasH > 2048) {
                Log("expanded_movesets_ui: %s invalid atlas dimensions %ux%u", path.c_str(), hdr.atlasW, hdr.atlasH);
                return false;
            }
            if (hdr.numSprites > 1024) {
                Log("expanded_movesets_ui: %s invalid sprite count %u", path.c_str(), hdr.numSprites);
                return false;
            }

            const size_t spriteBytes = static_cast<size_t>(hdr.numSprites) * sizeof(sdui::SpriteEntry);
            const size_t pixelBytes  = static_cast<size_t>(hdr.atlasW) * static_cast<size_t>(hdr.atlasH) * 4u;
            const size_t minFileSize = sizeof(sdui::FileHeader) + spriteBytes + pixelBytes;
            if (static_cast<size_t>(rawSize) < minFileSize) {
                Log("expanded_movesets_ui: %s truncated (%lld < %zu bytes)",
                    path.c_str(), static_cast<long long>(rawSize), minFileSize);
                return false;
            }

            std::vector<sdui::SpriteEntry> entries(hdr.numSprites);
            if (hdr.numSprites > 0 && !f.read(reinterpret_cast<char*>(entries.data()), static_cast<std::streamsize>(spriteBytes))) {
                return false;
            }

            std::vector<uint8_t> pixels(pixelBytes);
            if (!f.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(pixelBytes))) {
                return false;
            }

            std::unordered_map<std::string, SpriteRect> map;
            map.reserve(hdr.numSprites);
            const float invW = 1.0f / static_cast<float>(hdr.atlasW);
            const float invH = 1.0f / static_cast<float>(hdr.atlasH);
            for (const auto& e : entries) {
                const size_t len = strnlen(e.name, sizeof(e.name));
                if (len == 0 || e.w == 0 || e.h == 0) continue;
                if (static_cast<uint32_t>(e.x) + e.w > hdr.atlasW ||
                    static_cast<uint32_t>(e.y) + e.h > hdr.atlasH) continue;
                SpriteRect r{};
                r.u0 = static_cast<float>(e.x) * invW;
                r.v0 = static_cast<float>(e.y) * invH;
                r.u1 = static_cast<float>(e.x + e.w) * invW;
                r.v1 = static_cast<float>(e.y + e.h) * invH;
                r.w  = e.w;
                r.h  = e.h;
                map.emplace(std::string(e.name, len), r);
            }

            AcquireSRWLockExclusive(&gAssetLock);
            gAtlasW = hdr.atlasW;
            gAtlasH = hdr.atlasH;
            gAtlasPixels = std::move(pixels);
            gSprites = std::move(map);
            ++gAtlasGeneration;
            ReleaseSRWLockExclusive(&gAssetLock);

            Log("expanded_movesets_ui: loaded %s (%ux%u, %zu sprites)",
                path.c_str(), hdr.atlasW, hdr.atlasH, static_cast<size_t>(hdr.numSprites));
            return true;
        }

        // =====================================================================
        // Icon Mapping Helpers
        // =====================================================================
        const char* SpriteNameForIcon(OpgIcon icon, bool usingGamepad)
        {
            if (usingGamepad) {
                switch (icon) {
                case OpgIcon::Attack:  return "pad_x";
                case OpgIcon::Heavy:   return "pad_rb";
                case OpgIcon::Grapple: return "pad_rt";
                case OpgIcon::Counter: return "pad_y";
                case OpgIcon::Throw:    return "pad_b";
                case OpgIcon::Sprint:   return "pad_a";
                case OpgIcon::Carry:    return "pad_x";
                case OpgIcon::Interact: return "pad_b";
                default:                return nullptr;
                }
            }
            switch (icon) {
            case OpgIcon::Attack:   return "pc_lmb";
            case OpgIcon::Heavy:    return "pc_q";
            case OpgIcon::Grapple:  return "pc_f";
            case OpgIcon::Counter:  return "pc_rmb";
            case OpgIcon::Throw:    return "pc_r";
            case OpgIcon::Sprint:   return "pc_shift";
            case OpgIcon::Carry:    return nullptr; // Rendered as crisp OPG rounded-square [G] keycap pill
            case OpgIcon::Interact: return nullptr; // Rendered as crisp OPG rounded-square [E] keycap pill
            default:                return nullptr;
            }
        }

        const char* EmbeddedPcKeycapForIcon(OpgIcon icon)
        {
            switch (icon) {
            case OpgIcon::Carry:    return "G";
            case OpgIcon::Interact: return "E";
            default:                return nullptr;
            }
        }

        const char* FallbackBadgeForIcon(OpgIcon icon, bool usingGamepad)
        {
            if (usingGamepad) {
                switch (icon) {
                case OpgIcon::Attack:   return "[X]";
                case OpgIcon::Heavy:    return "[RB]";
                case OpgIcon::Grapple:  return "[RT]";
                case OpgIcon::Counter:  return "[Y]";
                case OpgIcon::Throw:    return "[B]";
                case OpgIcon::Sprint:   return "[A]";
                case OpgIcon::Carry:    return "[X]";
                case OpgIcon::Interact: return "[B]";
                default:                return "";
                }
            }
            switch (icon) {
            case OpgIcon::Attack:   return "[LMB]";
            case OpgIcon::Heavy:    return "[Q]";
            case OpgIcon::Grapple:  return "[F]";
            case OpgIcon::Counter:  return "[RMB]";
            case OpgIcon::Throw:    return "[R]";
            case OpgIcon::Sprint:   return "[SHIFT]";
            case OpgIcon::Carry:    return "[G]";
            case OpgIcon::Interact: return "[E]";
            default:                return "";
            }
        }

        // =====================================================================
        // Cached Transparent Text Overlay Rasterizer (GDI -> straight RGBA8)
        // =====================================================================
        constexpr int kTextSlots = 6; // 0..4 = bottom-right prompts, 5 = clinch ring label

        struct TextCacheKey
        {
            uint32_t texW = 0;
            uint32_t slotH = 0;
            uint8_t  promptCount = 0;
            uint8_t  usingGamepad = 0;
            uint8_t  clinchActive = 0;
            uint8_t  includeFallbackBadges = 0;
            uint8_t  highlights[5]{};
            uint8_t  icons[5]{};
            char     labels[5][32]{};
            char     clinchLabel[32]{};
        };

        void BuildTextCacheKey(TextCacheKey& key, const ExpandedMovesetsUiState& st,
                               uint32_t texW, uint32_t slotH, bool includeFallbackBadges)
        {
            std::memset(&key, 0, sizeof(key));
            key.texW = texW;
            key.slotH = slotH;
            key.promptCount = st.visible ? (std::min)(st.promptCount, static_cast<uint8_t>(5)) : 0;
            key.usingGamepad = st.usingGamepad ? 1 : 0;
            key.clinchActive = st.clinchActive ? 1 : 0;
            key.includeFallbackBadges = includeFallbackBadges ? 1 : 0;
            for (uint8_t i = 0; i < key.promptCount; ++i) {
                key.highlights[i] = st.prompts[i].highlight ? 1 : 0;
                key.icons[i] = static_cast<uint8_t>(st.prompts[i].icon);
                std::strncpy(key.labels[i], st.prompts[i].label, 31);
            }
            if (st.clinchActive) {
                std::strncpy(key.clinchLabel, st.clinchLabel, 31);
            }
        }

        // Rasterizes floating white/gold text with a soft dark drop shadow onto a
        // 100% alpha-transparent RGBA8 buffer (ZERO background box).
        bool RasterizeTextSlots(const TextCacheKey& key, const std::string& fontFamily,
                                float scale, std::vector<uint8_t>& outRgba)
        {
            const uint32_t texW = key.texW;
            const uint32_t slotH = key.slotH;
            const uint32_t texH = slotH * kTextSlots;
            if (texW == 0 || texH == 0) return false;

            BITMAPINFO bi{};
            bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth       = static_cast<LONG>(texW);
            bi.bmiHeader.biHeight      = -static_cast<LONG>(texH);
            bi.bmiHeader.biPlanes      = 1;
            bi.bmiHeader.biBitCount    = 32;
            bi.bmiHeader.biCompression = BI_RGB;

            HDC dc = CreateCompatibleDC(nullptr);
            if (!dc) return false;
            void* dibPixels = nullptr;
            HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &dibPixels, nullptr, 0);
            if (!dib || !dibPixels) {
                if (dib) DeleteObject(dib);
                DeleteDC(dc);
                return false;
            }

            HGDIOBJ oldBmp = SelectObject(dc, dib);
            PatBlt(dc, 0, 0, static_cast<int>(texW), static_cast<int>(texH), BLACKNESS);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));

            const int promptFontPx = (std::max)(13, static_cast<int>(std::lround(21.0f * scale)));
            const int clinchFontPx = (std::max)(12, static_cast<int>(std::lround(17.0f * scale)));
            const int keyFontPx    = (std::max)(12, static_cast<int>(std::lround(17.0f * scale)));
            const int rightPad     = (std::max)(6, static_cast<int>(std::lround(8.0f * scale)));
            const int pillSize     = (std::max)(20, static_cast<int>(std::lround(28.0f * scale)));
            const int pillGap      = (std::max)(8, static_cast<int>(std::lround(11.0f * scale)));

            HFONT promptFont = CreateFontA(
                -promptFontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFamily.c_str());
            HFONT clinchFont = CreateFontA(
                -clinchFontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFamily.c_str());
            HFONT keyFont = CreateFontA(
                -keyFontPx, 0, 0, 0, FW_EXTRABOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFamily.c_str());

            bool anyEmbeddedPill = false;
            HGDIOBJ oldFont = promptFont ? SelectObject(dc, promptFont) : nullptr;
            for (uint8_t i = 0; i < key.promptCount; ++i) {
                if (!key.labels[i][0] && !key.includeFallbackBadges) continue;
                const OpgIcon ic = static_cast<OpgIcon>(key.icons[i]);
                const char* pillKey = (!key.includeFallbackBadges && !key.usingGamepad)
                                      ? EmbeddedPcKeycapForIcon(ic) : nullptr;
                if (pillKey) anyEmbeddedPill = true;

                char textBuf[64]{};
                if (key.includeFallbackBadges) {
                    const char* badge = FallbackBadgeForIcon(ic, key.usingGamepad != 0);
                    if (badge[0]) {
                        std::snprintf(textBuf, sizeof(textBuf), "%s  %s", key.labels[i], badge);
                    } else {
                        std::strncpy(textBuf, key.labels[i], sizeof(textBuf) - 1);
                    }
                } else {
                    std::strncpy(textBuf, key.labels[i], sizeof(textBuf) - 1);
                }
                const LONG rowRight = static_cast<LONG>(texW) - rightPad - (pillKey ? (pillSize + pillGap) : 0);
                RECT rc{
                    rightPad,
                    static_cast<LONG>(i * slotH),
                    rowRight,
                    static_cast<LONG>((i + 1) * slotH)
                };
                DrawTextA(dc, textBuf, -1, &rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            }

            if (key.clinchActive && key.clinchLabel[0]) {
                if (clinchFont) SelectObject(dc, clinchFont);
                RECT rc{
                    rightPad,
                    static_cast<LONG>(5u * slotH),
                    static_cast<LONG>(texW) - rightPad,
                    static_cast<LONG>(6u * slotH)
                };
                DrawTextA(dc, key.clinchLabel, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            }

            GdiFlush();

            // Extract grayscale glyph mask from green channel
            const auto* src = static_cast<const uint8_t*>(dibPixels);
            const size_t numPx = static_cast<size_t>(texW) * texH;
            std::vector<uint8_t> mask(numPx);
            for (size_t i = 0; i < numPx; ++i) {
                mask[i] = src[i * 4u + 1u];
            }

            // Rasterize centered keycap glyph masks for embedded PC keycap pills ([G], [E])
            std::vector<uint8_t> keyMask;
            const int pillRight = static_cast<int>(texW) - rightPad;
            const int pillLeft  = pillRight - pillSize;
            if (anyEmbeddedPill) {
                PatBlt(dc, 0, 0, static_cast<int>(texW), static_cast<int>(texH), BLACKNESS);
                if (keyFont) SelectObject(dc, keyFont);
                for (uint8_t i = 0; i < key.promptCount; ++i) {
                    const char* pillKey = EmbeddedPcKeycapForIcon(static_cast<OpgIcon>(key.icons[i]));
                    if (!pillKey) continue;
                    const int pillTop = static_cast<int>(i * slotH) + (static_cast<int>(slotH) - pillSize) / 2;
                    RECT krc{ pillLeft, pillTop, pillRight, pillTop + pillSize };
                    DrawTextA(dc, pillKey, -1, &krc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
                GdiFlush();
                keyMask.resize(numPx);
                for (size_t i = 0; i < numPx; ++i) {
                    keyMask[i] = src[i * 4u + 1u];
                }
            }

            if (oldFont) SelectObject(dc, oldFont);
            if (promptFont) DeleteObject(promptFont);
            if (clinchFont) DeleteObject(clinchFont);
            if (keyFont) DeleteObject(keyFont);

            SelectObject(dc, oldBmp);
            DeleteObject(dib);
            DeleteDC(dc);

            // Compose straight-alpha RGBA8 with a soft dark drop shadow (zero background box!)
            outRgba.assign(numPx * 4u, 0u);
            const int shadowOx = (std::max)(1, static_cast<int>(std::lround(1.25f * scale)));
            const int shadowOy = (std::max)(1, static_cast<int>(std::lround(1.75f * scale)));

            static constexpr float kKernel[3][3] = {
                { 0.075f, 0.125f, 0.075f },
                { 0.125f, 0.200f, 0.125f },
                { 0.075f, 0.125f, 0.075f }
            };

            for (uint32_t slot = 0; slot < kTextSlots; ++slot) {
                if (slot < 5 && slot >= key.promptCount) continue;
                if (slot == 5 && (!key.clinchActive || !key.clinchLabel[0])) continue;
                const uint32_t yBegin = slot * slotH;
                const uint32_t yEnd   = yBegin + slotH;

                float fgR = 248.0f, fgG = 248.0f, fgB = 250.0f;
                if (slot < 5 && key.highlights[slot]) {
                    fgR = 255.0f; fgG = 228.0f; fgB = 136.0f; // Warm gold for highlighted prompt
                } else if (slot == 5) {
                    fgR = 246.0f; fgG = 242.0f; fgB = 230.0f; // Crisp warm white for clinch label
                }

                for (uint32_t y = yBegin; y < yEnd; ++y) {
                    for (uint32_t x = 0; x < texW; ++x) {
                        const float aFg = static_cast<float>(mask[static_cast<size_t>(y) * texW + x]) * (1.0f / 255.0f);

                        // Sample blurred shadow mask offset by (-shadowOx, -shadowOy), clamped to slot
                        float shSum = 0.0f;
                        const int baseSx = static_cast<int>(x) - shadowOx;
                        const int baseSy = static_cast<int>(y) - shadowOy;
                        for (int ky = -1; ky <= 1; ++ky) {
                            const int sy = baseSy + ky;
                            if (sy < static_cast<int>(yBegin) || sy >= static_cast<int>(yEnd)) continue;
                            const size_t rowOff = static_cast<size_t>(sy) * texW;
                            for (int kx = -1; kx <= 1; ++kx) {
                                const int sx = baseSx + kx;
                                if (sx < 0 || sx >= static_cast<int>(texW)) continue;
                                shSum += static_cast<float>(mask[rowOff + static_cast<size_t>(sx)]) * kKernel[ky + 1][kx + 1];
                            }
                        }
                        const float aSh = (std::min)(1.0f, (shSum * (1.0f / 255.0f)) * 1.15f) * 0.78f;

                        // Porter-Duff foreground over dark drop shadow -> straight RGBA
                        const float aOut = aFg + aSh * (1.0f - aFg);
                        if (aOut <= 0.002f) continue;

                        const float invA = aFg / aOut;
                        const size_t dst = (static_cast<size_t>(y) * texW + x) * 4u;
                        outRgba[dst + 0] = static_cast<uint8_t>((std::min)(255.0f, fgR * invA + 0.5f));
                        outRgba[dst + 1] = static_cast<uint8_t>((std::min)(255.0f, fgG * invA + 0.5f));
                        outRgba[dst + 2] = static_cast<uint8_t>((std::min)(255.0f, fgB * invA + 0.5f));
                        outRgba[dst + 3] = static_cast<uint8_t>((std::min)(255.0f, aOut * 255.0f + 0.5f));
                    }
                }
            }

            // Composite AA rounded-square white OPG monochrome keycap pills ([G], [E]) for PC carry prompts
            if (anyEmbeddedPill && !keyMask.empty()) {
                const float halfSz = pillSize * 0.5f;
                const float cornerR = std::clamp(5.0f * scale, 3.0f, 9.0f);
                const float innerHalf = halfSz - cornerR;

                auto sdRoundedBox = [innerHalf, cornerR](float px, float py) -> float {
                    const float qx = std::fabs(px) - innerHalf;
                    const float qy = std::fabs(py) - innerHalf;
                    const float mx = (std::max)(qx, 0.0f);
                    const float my = (std::max)(qy, 0.0f);
                    return std::hypot(mx, my) + (std::min)((std::max)(qx, qy), 0.0f) - cornerR;
                };

                for (uint8_t i = 0; i < key.promptCount; ++i) {
                    if (!EmbeddedPcKeycapForIcon(static_cast<OpgIcon>(key.icons[i]))) continue;
                    const int pillTop = static_cast<int>(i * slotH) + (static_cast<int>(slotH) - pillSize) / 2;
                    const float cx = static_cast<float>(pillLeft) + halfSz;
                    const float cy = static_cast<float>(pillTop) + halfSz;
                    const int x0 = (std::max)(0, pillLeft - 3);
                    const int x1 = (std::min)(static_cast<int>(texW), pillRight + 4);
                    const int y0 = (std::max)(static_cast<int>(i * slotH), pillTop - 2);
                    const int y1 = (std::min)(static_cast<int>((i + 1u) * slotH), pillTop + pillSize + 4);

                    for (int y = y0; y < y1; ++y) {
                        for (int x = x0; x < x1; ++x) {
                            const float dFill = sdRoundedBox(static_cast<float>(x) + 0.5f - cx, static_cast<float>(y) + 0.5f - cy);
                            const float aFill = std::clamp(0.5f - dFill, 0.0f, 1.0f);
                            const float dSh   = sdRoundedBox(static_cast<float>(x) + 0.5f - (cx + 1.4f * scale), static_cast<float>(y) + 0.5f - (cy + 1.8f * scale));
                            const float aSh   = std::clamp((1.0f - dSh) * 0.5f, 0.0f, 1.0f) * 0.55f;
                            const float aOut  = aFill + aSh * (1.0f - aFill);
                            if (aOut <= 0.002f) continue;

                            const float gCov = static_cast<float>(keyMask[static_cast<size_t>(y) * texW + static_cast<size_t>(x)]) * (1.0f / 255.0f);
                            const float pillLum = 248.0f * (1.0f - gCov) + 18.0f * gCov;
                            const float invA = aFill / aOut;
                            const size_t dst = (static_cast<size_t>(y) * texW + static_cast<size_t>(x)) * 4u;
                            outRgba[dst + 0] = static_cast<uint8_t>(std::clamp(pillLum * invA + 0.5f, 0.0f, 255.0f));
                            outRgba[dst + 1] = static_cast<uint8_t>(std::clamp(pillLum * invA + 0.5f, 0.0f, 255.0f));
                            outRgba[dst + 2] = static_cast<uint8_t>(std::clamp((pillLum + 2.0f * (1.0f - gCov)) * invA + 0.5f, 0.0f, 255.0f));
                            outRgba[dst + 3] = static_cast<uint8_t>(std::clamp(aOut * 255.0f + 0.5f, 0.0f, 255.0f));
                        }
                    }
                }
            }
            return true;
        }

        // =====================================================================
        // Cached Transparent NPC Interaction Prompt Rasterizer (OPG Style)
        // Slot 0 = Mood Header + Hairline Accent Rule
        // Slot 1 = Greet Row  (label + keycap pill)
        // Slot 2 = Antag Row  (label + keycap pill)
        // Slot 3 = Defuse Row (label + keycap pill)
        // =====================================================================
        constexpr int kNpcTextSlots = 4;

        struct NpcTextCacheKey
        {
            uint32_t texW = 0;
            uint32_t slotH = 0;
            int      moodLevel = 0;
            uint8_t  usingGamepad = 0;
            uint8_t  embedPills = 1;
            uint8_t  canGreet = 0;
            uint8_t  canAntag = 0;
            uint8_t  canDefuse = 0;
            char     header[48]{};
            char     greetLabel[24]{};
            char     antagLabel[24]{};
            char     defuseLabel[24]{};
        };

        void BuildNpcTextCacheKey(NpcTextCacheKey& key, const NpcInteractUiSnapshot& st,
                                  uint32_t texW, uint32_t slotH, bool embedPills)
        {
            std::memset(&key, 0, sizeof(key));
            key.texW         = texW;
            key.slotH        = slotH;
            key.moodLevel    = st.moodLevel;
            key.usingGamepad = st.usingGamepad ? 1 : 0;
            key.embedPills   = embedPills ? 1 : 0;
            key.canGreet     = st.canGreet ? 1 : 0;
            key.canAntag     = st.canAntagonize ? 1 : 0;
            key.canDefuse    = st.canDefuse ? 1 : 0;
            std::strncpy(key.header, st.header, sizeof(key.header) - 1);
            std::strncpy(key.greetLabel, st.greetLabel, sizeof(key.greetLabel) - 1);
            std::strncpy(key.antagLabel, st.antagLabel, sizeof(key.antagLabel) - 1);
            std::strncpy(key.defuseLabel, st.defuseLabel, sizeof(key.defuseLabel) - 1);
        }

        void MoodHeaderColor(int moodLevel, float& r, float& g, float& b)
        {
            switch (moodLevel) {
            case 1:  r = 152.f; g = 242.f; b = 182.f; break; // Friendly: soft mint green
            case 2:  r = 255.f; g = 208.f; b = 104.f; break; // Annoyed: warm amber
            case 3:  r = 255.f; g = 136.f; b = 74.f;  break; // Agitated: vivid orange-amber
            case 4:  r = 255.f; g = 88.f;  b = 78.f;  break; // Hostile / Flee: crisp red-coral
            case 5:  r = 148.f; g = 224.f; b = 248.f; break; // Defused / Calmed: cool sky-mint
            default: r = 244.f; g = 242.f; b = 236.f; break; // Neutral: warm OPG off-white
            }
        }

        bool RasterizeNpcInteractSlots(const NpcTextCacheKey& key, const std::string& fontFamily,
                                       float scale, std::vector<uint8_t>& outRgba)
        {
            const uint32_t texW  = key.texW;
            const uint32_t slotH = key.slotH;
            const uint32_t texH  = slotH * kNpcTextSlots;
            if (texW == 0 || texH == 0) return false;

            BITMAPINFO bi{};
            bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth       = static_cast<LONG>(texW);
            bi.bmiHeader.biHeight      = -static_cast<LONG>(texH);
            bi.bmiHeader.biPlanes      = 1;
            bi.bmiHeader.biBitCount    = 32;
            bi.bmiHeader.biCompression = BI_RGB;

            HDC dc = CreateCompatibleDC(nullptr);
            if (!dc) return false;
            void* dibPixels = nullptr;
            HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &dibPixels, nullptr, 0);
            if (!dib || !dibPixels) {
                if (dib) DeleteObject(dib);
                DeleteDC(dc);
                return false;
            }

            HGDIOBJ oldBmp = SelectObject(dc, dib);
            PatBlt(dc, 0, 0, static_cast<int>(texW), static_cast<int>(texH), BLACKNESS);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));

            const int headerFontPx = (std::max)(12, static_cast<int>(std::lround(16.0f * scale)));
            const int promptFontPx = (std::max)(13, static_cast<int>(std::lround(21.0f * scale)));
            const int keyFontPx    = (std::max)(12, static_cast<int>(std::lround(17.0f * scale)));
            const int rightPad     = (std::max)(6,  static_cast<int>(std::lround(8.0f * scale)));
            const int pillSize     = (std::max)(20, static_cast<int>(std::lround(28.0f * scale)));
            const int pillGap      = (std::max)(8,  static_cast<int>(std::lround(12.0f * scale)));
            const int labelRightX  = static_cast<int>(texW) - rightPad - (key.embedPills ? (pillSize + pillGap) : 0);

            HFONT headerFont = CreateFontA(
                -headerFontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFamily.c_str());
            HFONT promptFont = CreateFontA(
                -promptFontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFamily.c_str());
            HFONT keyFont = CreateFontA(
                -keyFontPx, 0, 0, 0, FW_EXTRABOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFamily.c_str());

            HGDIOBJ oldFont = headerFont ? SelectObject(dc, headerFont) : nullptr;
            LONG headerTextW = 0;
            if (key.header[0]) {
                RECT measureRc{ 0, 0, static_cast<LONG>(texW), static_cast<LONG>(slotH) };
                DrawTextA(dc, key.header, -1, &measureRc, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
                headerTextW = measureRc.right - measureRc.left;
                RECT rc{
                    rightPad,
                    0,
                    static_cast<LONG>(texW) - rightPad,
                    static_cast<LONG>(slotH) - (std::max)(4, static_cast<int>(std::lround(6.0f * scale)))
                };
                DrawTextA(dc, key.header, -1, &rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            }

            if (promptFont) SelectObject(dc, promptFont);
            const bool rowEnabled[3] = { key.canGreet != 0, key.canAntag != 0, key.canDefuse != 0 };
            const char* rowText[3]   = { key.greetLabel, key.antagLabel, key.defuseLabel };
            const char* rowKey[3]    = {
                key.usingGamepad ? "Y" : "E",
                key.usingGamepad ? "X" : "Q",
                key.usingGamepad ? "B" : "R"
            };

            for (int r = 0; r < 3; ++r) {
                if (!rowEnabled[r] || !rowText[r][0]) continue;
                const uint32_t slot = static_cast<uint32_t>(r + 1);
                RECT rc{
                    rightPad,
                    static_cast<LONG>(slot * slotH),
                    labelRightX,
                    static_cast<LONG>((slot + 1u) * slotH)
                };
                DrawTextA(dc, rowText[r], -1, &rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            }

            GdiFlush();

            // Copy label glyph mask from green channel
            const auto* src = static_cast<const uint8_t*>(dibPixels);
            const size_t numPx = static_cast<size_t>(texW) * texH;
            std::vector<uint8_t> textMask(numPx);
            for (size_t i = 0; i < numPx; ++i) {
                textMask[i] = src[i * 4u + 1u];
            }

            // Rasterize centered keycap glyph masks separately when embedding OPG PC keycap pills
            std::vector<uint8_t> keyMask;
            const int pillRight = static_cast<int>(texW) - rightPad;
            const int pillLeft  = pillRight - pillSize;
            if (key.embedPills) {
                PatBlt(dc, 0, 0, static_cast<int>(texW), static_cast<int>(texH), BLACKNESS);
                if (keyFont) SelectObject(dc, keyFont);
                for (int r = 0; r < 3; ++r) {
                    if (!rowEnabled[r] || !rowText[r][0]) continue;
                    const uint32_t slot = static_cast<uint32_t>(r + 1);
                    const int pillTop = static_cast<int>(slot * slotH) + (static_cast<int>(slotH) - pillSize) / 2;
                    RECT krc{ pillLeft, pillTop, pillRight, pillTop + pillSize };
                    DrawTextA(dc, rowKey[r], -1, &krc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
                GdiFlush();
                keyMask.resize(numPx);
                for (size_t i = 0; i < numPx; ++i) {
                    keyMask[i] = src[i * 4u + 1u];
                }
            }

            if (oldFont) SelectObject(dc, oldFont);
            if (headerFont) DeleteObject(headerFont);
            if (promptFont) DeleteObject(promptFont);
            if (keyFont) DeleteObject(keyFont);
            SelectObject(dc, oldBmp);
            DeleteObject(dib);
            DeleteDC(dc);

            outRgba.assign(numPx * 4u, 0u);
            const int shadowOx = (std::max)(1, static_cast<int>(std::lround(1.25f * scale)));
            const int shadowOy = (std::max)(1, static_cast<int>(std::lround(1.75f * scale)));

            static constexpr float kKernel[3][3] = {
                { 0.075f, 0.125f, 0.075f },
                { 0.125f, 0.200f, 0.125f },
                { 0.075f, 0.125f, 0.075f }
            };

            float hdrR = 244.f, hdrG = 242.f, hdrB = 236.f;
            MoodHeaderColor(key.moodLevel, hdrR, hdrG, hdrB);

            // Composite text + drop shadow for all 4 slots
            for (uint32_t slot = 0; slot < kNpcTextSlots; ++slot) {
                if (slot == 0 && !key.header[0]) continue;
                if (slot >= 1 && (!rowEnabled[slot - 1] || !rowText[slot - 1][0])) continue;
                const uint32_t yBegin = slot * slotH;
                const uint32_t yEnd   = yBegin + slotH;
                const float fgR = (slot == 0) ? hdrR : 248.0f;
                const float fgG = (slot == 0) ? hdrG : 248.0f;
                const float fgB = (slot == 0) ? hdrB : 250.0f;

                for (uint32_t y = yBegin; y < yEnd; ++y) {
                    for (uint32_t x = 0; x < texW; ++x) {
                        const float aFg = static_cast<float>(textMask[static_cast<size_t>(y) * texW + x]) * (1.0f / 255.0f);
                        float shSum = 0.0f;
                        const int baseSx = static_cast<int>(x) - shadowOx;
                        const int baseSy = static_cast<int>(y) - shadowOy;
                        for (int ky = -1; ky <= 1; ++ky) {
                            const int sy = baseSy + ky;
                            if (sy < static_cast<int>(yBegin) || sy >= static_cast<int>(yEnd)) continue;
                            const size_t rowOff = static_cast<size_t>(sy) * texW;
                            for (int kx = -1; kx <= 1; ++kx) {
                                const int sx = baseSx + kx;
                                if (sx < 0 || sx >= static_cast<int>(texW)) continue;
                                shSum += static_cast<float>(textMask[rowOff + static_cast<size_t>(sx)]) * kKernel[ky + 1][kx + 1];
                            }
                        }
                        const float aSh  = (std::min)(1.0f, (shSum * (1.0f / 255.0f)) * 1.15f) * 0.80f;
                        const float aOut = aFg + aSh * (1.0f - aFg);
                        if (aOut <= 0.002f) continue;

                        const float invA = aFg / aOut;
                        const size_t dst = (static_cast<size_t>(y) * texW + x) * 4u;
                        outRgba[dst + 0] = static_cast<uint8_t>((std::min)(255.0f, fgR * invA + 0.5f));
                        outRgba[dst + 1] = static_cast<uint8_t>((std::min)(255.0f, fgG * invA + 0.5f));
                        outRgba[dst + 2] = static_cast<uint8_t>((std::min)(255.0f, fgB * invA + 0.5f));
                        outRgba[dst + 3] = static_cast<uint8_t>((std::min)(255.0f, aOut * 255.0f + 0.5f));
                    }
                }
            }

            // Sleek mood-tinted hairline accent bar right beneath the header text (Slot 0)
            if (key.header[0]) {
                const int barH     = (std::max)(2, static_cast<int>(std::lround(2.0f * scale)));
                const int barY     = static_cast<int>(slotH) - barH - 2;
                const int barRight = static_cast<int>(texW) - rightPad;
                const int barMinW  = (std::max)(static_cast<int>(headerTextW) + 12, static_cast<int>(std::lround(120.0f * scale)));
                const int barLeft  = (std::max)(rightPad, barRight - barMinW);
                for (int y = (std::max)(0, barY); y < (std::min)(static_cast<int>(slotH), barY + barH + 1); ++y) {
                    const bool isShadowRow = (y == barY + barH);
                    for (int x = barLeft; x < barRight; ++x) {
                        // Gentle left-edge fade so the rule looks sleek and unboxed
                        const float t = static_cast<float>(x - barLeft) / static_cast<float>((std::max)(1, barRight - barLeft));
                        const float fade = std::clamp(t * 2.4f, 0.0f, 1.0f);
                        const float a = (isShadowRow ? 0.45f : 0.88f) * fade;
                        const size_t dst = (static_cast<size_t>(y) * texW + static_cast<size_t>(x)) * 4u;
                        if (isShadowRow) {
                            if (outRgba[dst + 3] == 0) {
                                outRgba[dst + 0] = 0;
                                outRgba[dst + 1] = 0;
                                outRgba[dst + 2] = 0;
                                outRgba[dst + 3] = static_cast<uint8_t>(a * 255.0f + 0.5f);
                            }
                        } else {
                            outRgba[dst + 0] = static_cast<uint8_t>(hdrR);
                            outRgba[dst + 1] = static_cast<uint8_t>(hdrG);
                            outRgba[dst + 2] = static_cast<uint8_t>(hdrB);
                            outRgba[dst + 3] = static_cast<uint8_t>(a * 255.0f + 0.5f);
                        }
                    }
                }
            }

            // Crisp AA rounded-square OPG monochrome keycap pills ([E], [Q], [R])
            if (key.embedPills && !keyMask.empty()) {
                const float halfSz = pillSize * 0.5f;
                const float cornerR = std::clamp(5.0f * scale, 3.0f, 9.0f);
                const float innerHalf = halfSz - cornerR;

                auto sdRoundedBox = [innerHalf, cornerR](float px, float py) -> float {
                    const float qx = std::fabs(px) - innerHalf;
                    const float qy = std::fabs(py) - innerHalf;
                    const float mx = (std::max)(qx, 0.0f);
                    const float my = (std::max)(qy, 0.0f);
                    return std::hypot(mx, my) + (std::min)((std::max)(qx, qy), 0.0f) - cornerR;
                };

                for (int r = 0; r < 3; ++r) {
                    if (!rowEnabled[r] || !rowText[r][0]) continue;
                    const uint32_t slot = static_cast<uint32_t>(r + 1);
                    const int pillTop = static_cast<int>(slot * slotH) + (static_cast<int>(slotH) - pillSize) / 2;
                    const float cx = static_cast<float>(pillLeft) + halfSz;
                    const float cy = static_cast<float>(pillTop) + halfSz;
                    const int x0 = (std::max)(0, pillLeft - 3);
                    const int x1 = (std::min)(static_cast<int>(texW), pillRight + 4);
                    const int y0 = (std::max)(static_cast<int>(slot * slotH), pillTop - 2);
                    const int y1 = (std::min)(static_cast<int>((slot + 1u) * slotH), pillTop + pillSize + 4);

                    for (int y = y0; y < y1; ++y) {
                        for (int x = x0; x < x1; ++x) {
                            const float dFill = sdRoundedBox(static_cast<float>(x) + 0.5f - cx, static_cast<float>(y) + 0.5f - cy);
                            const float aFill = std::clamp(0.5f - dFill, 0.0f, 1.0f);
                            const float dSh   = sdRoundedBox(static_cast<float>(x) + 0.5f - (cx + 1.4f * scale), static_cast<float>(y) + 0.5f - (cy + 1.8f * scale));
                            const float aSh   = std::clamp((1.0f - dSh) * 0.5f, 0.0f, 1.0f) * 0.55f;
                            const float aOut  = aFill + aSh * (1.0f - aFill);
                            if (aOut <= 0.002f) continue;

                            // Punch crisp dark glyph out of bright white OPG keycap pill
                            const float gCov = static_cast<float>(keyMask[static_cast<size_t>(y) * texW + static_cast<size_t>(x)]) * (1.0f / 255.0f);
                            const float pillLum = 248.0f * (1.0f - gCov) + 18.0f * gCov;
                            const float invA = aFill / aOut;
                            const size_t dst = (static_cast<size_t>(y) * texW + static_cast<size_t>(x)) * 4u;
                            outRgba[dst + 0] = static_cast<uint8_t>(std::clamp(pillLum * invA + 0.5f, 0.0f, 255.0f));
                            outRgba[dst + 1] = static_cast<uint8_t>(std::clamp(pillLum * invA + 0.5f, 0.0f, 255.0f));
                            outRgba[dst + 2] = static_cast<uint8_t>(std::clamp((pillLum + 2.0f * (1.0f - gCov)) * invA + 0.5f, 0.0f, 255.0f));
                            outRgba[dst + 3] = static_cast<uint8_t>(std::clamp(aOut * 255.0f + 0.5f, 0.0f, 255.0f));
                        }
                    }
                }
            }
            return true;
        }

        // =====================================================================
        // D3D11 Pipeline State Guard (saves & restores ALL touched stages)
        // =====================================================================
        struct D3D11StateBackup
        {
            ID3D11DeviceContext* ctx = nullptr;

            ComPtr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
            ComPtr<ID3D11DepthStencilView> dsv;

            UINT numViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};

            ComPtr<ID3D11BlendState> blendState;
            float blendFactor[4]{};
            UINT sampleMask = 0xFFFFFFFFu;

            ComPtr<ID3D11DepthStencilState> depthStencilState;
            UINT stencilRef = 0;

            ComPtr<ID3D11RasterizerState> rasterizerState;

            ComPtr<ID3D11InputLayout> inputLayout;
            D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

            ComPtr<ID3D11VertexShader>   vs;
            ComPtr<ID3D11PixelShader>    ps;
            ComPtr<ID3D11GeometryShader> gs;
            ComPtr<ID3D11HullShader>     hs;
            ComPtr<ID3D11DomainShader>   ds;

            ComPtr<ID3D11Buffer>             vsCb0;
            ComPtr<ID3D11Buffer>             psCb0;
            ComPtr<ID3D11ShaderResourceView> psSrv0;
            ComPtr<ID3D11SamplerState>       psSamp0;

            explicit D3D11StateBackup(ID3D11DeviceContext* context) : ctx(context)
            {
                if (!ctx) return;

                ID3D11RenderTargetView* rawRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
                ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rawRtvs, &dsv);
                for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
                    rtvs[i].Attach(rawRtvs[i]);
                }

                ctx->RSGetViewports(&numViewports, viewports);
                ctx->OMGetBlendState(&blendState, blendFactor, &sampleMask);
                ctx->OMGetDepthStencilState(&depthStencilState, &stencilRef);
                ctx->RSGetState(&rasterizerState);
                ctx->IAGetInputLayout(&inputLayout);
                ctx->IAGetPrimitiveTopology(&topology);

                ctx->VSGetShader(&vs, nullptr, nullptr);
                ctx->PSGetShader(&ps, nullptr, nullptr);
                ctx->GSGetShader(&gs, nullptr, nullptr);
                ctx->HSGetShader(&hs, nullptr, nullptr);
                ctx->DSGetShader(&ds, nullptr, nullptr);

                ctx->VSGetConstantBuffers(0, 1, &vsCb0);
                ctx->PSGetConstantBuffers(0, 1, &psCb0);
                ctx->PSGetShaderResources(0, 1, &psSrv0);
                ctx->PSGetSamplers(0, 1, &psSamp0);
            }

            ~D3D11StateBackup()
            {
                if (!ctx) return;

                ctx->PSSetShaderResources(0, 1, psSrv0.GetAddressOf());
                ctx->PSSetSamplers(0, 1, psSamp0.GetAddressOf());
                ctx->VSSetConstantBuffers(0, 1, vsCb0.GetAddressOf());
                ctx->PSSetConstantBuffers(0, 1, psCb0.GetAddressOf());

                ctx->VSSetShader(vs.Get(), nullptr, 0);
                ctx->PSSetShader(ps.Get(), nullptr, 0);
                ctx->GSSetShader(gs.Get(), nullptr, 0);
                ctx->HSSetShader(hs.Get(), nullptr, 0);
                ctx->DSSetShader(ds.Get(), nullptr, 0);

                ctx->IASetInputLayout(inputLayout.Get());
                ctx->IASetPrimitiveTopology(topology);
                ctx->RSSetState(rasterizerState.Get());
                ctx->RSSetViewports(numViewports, viewports);
                ctx->OMSetDepthStencilState(depthStencilState.Get(), stencilRef);
                ctx->OMSetBlendState(blendState.Get(), blendFactor, sampleMask);

                ID3D11RenderTargetView* rawRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
                for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
                    rawRtvs[i] = rtvs[i].Get();
                }
                ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rawRtvs, dsv.Get());
            }

            D3D11StateBackup(const D3D11StateBackup&) = delete;
            D3D11StateBackup& operator=(const D3D11StateBackup&) = delete;
        };

        // =====================================================================
        // D3D11 Overlay Renderer (lazy-initialized on Present thread)
        // =====================================================================
        struct OpgOverlayRenderer
        {
            ComPtr<ID3D11Device>            device;
            ComPtr<ID3D11VertexShader>      vs;
            ComPtr<ID3D11PixelShader>       ps;
            ComPtr<ID3D11Buffer>            quadCb;
            ComPtr<ID3D11BlendState>        blend;
            ComPtr<ID3D11DepthStencilState> depthOff;
            ComPtr<ID3D11RasterizerState>   raster;
            ComPtr<ID3D11SamplerState>      linearClamp;

            // Uploaded OPG sprite atlas (opg_ui.sdui)
            ComPtr<ID3D11Texture2D>          atlasTex;
            ComPtr<ID3D11ShaderResourceView> atlasSrv;
            uint32_t                         uploadedAtlasGen = 0;

            // Cached transparent text-label overlay texture
            ComPtr<ID3D11Texture2D>          textTex;
            ComPtr<ID3D11ShaderResourceView> textSrv;
            uint32_t                         textTexW = 0;
            uint32_t                         textTexH = 0;
            TextCacheKey                     lastTextKey{};
            bool                             hasTextKey = false;

            // Cached transparent NPC interaction prompt overlay texture
            ComPtr<ID3D11Texture2D>          npcTextTex;
            ComPtr<ID3D11ShaderResourceView> npcTextSrv;
            uint32_t                         npcTextTexW = 0;
            uint32_t                         npcTextTexH = 0;
            NpcTextCacheKey                  lastNpcKey{};
            bool                             hasNpcKey = false;

            bool ready = false;
            bool initFailed = false;

            void Reset()
            {
                device.Reset();
                vs.Reset();
                ps.Reset();
                quadCb.Reset();
                blend.Reset();
                depthOff.Reset();
                raster.Reset();
                linearClamp.Reset();
                atlasTex.Reset();
                atlasSrv.Reset();
                uploadedAtlasGen = 0;
                textTex.Reset();
                textSrv.Reset();
                textTexW = 0;
                textTexH = 0;
                hasTextKey = false;
                npcTextTex.Reset();
                npcTextSrv.Reset();
                npcTextTexW = 0;
                npcTextTexH = 0;
                hasNpcKey = false;
                ready = false;
                initFailed = false;
            }

            bool EnsureInit(ID3D11Device* dev)
            {
                if (!dev) return false;
                if (device.Get() != dev) {
                    Reset();
                    device = dev;
                }
                if (ready) return true;
                if (initFailed) return false;

                D3DCompile_t compile = ResolveD3DCompile();
                if (!compile) {
                    initFailed = true;
                    return false;
                }

                ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
                constexpr UINT kFlags = 0x00008000u /* OPT_L3 */ | 0x00000800u /* STRICT */;
                HRESULT hr = compile(
                    kOverlayHlsl, sizeof(kOverlayHlsl) - 1, "opg_overlay.hlsl",
                    nullptr, nullptr, "vs_main", "vs_4_0", kFlags, 0, &vsBlob, &errBlob);
                if (FAILED(hr) || !vsBlob) {
                    Log("expanded_movesets_ui: VS compile failed hr=0x%08X %s",
                        static_cast<unsigned>(hr),
                        errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "");
                    initFailed = true;
                    return false;
                }
                errBlob.Reset();

                hr = compile(
                    kOverlayHlsl, sizeof(kOverlayHlsl) - 1, "opg_overlay.hlsl",
                    nullptr, nullptr, "ps_main", "ps_4_0", kFlags, 0, &psBlob, &errBlob);
                if (FAILED(hr) || !psBlob) {
                    Log("expanded_movesets_ui: PS compile failed hr=0x%08X %s",
                        static_cast<unsigned>(hr),
                        errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "");
                    initFailed = true;
                    return false;
                }

                if (FAILED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)) ||
                    FAILED(dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps))) {
                    Log("expanded_movesets_ui: shader creation failed");
                    initFailed = true;
                    return false;
                }

                D3D11_BUFFER_DESC cbDesc{};
                cbDesc.ByteWidth = sizeof(QuadCB);
                cbDesc.Usage     = D3D11_USAGE_DEFAULT;
                cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                if (FAILED(dev->CreateBuffer(&cbDesc, nullptr, &quadCb))) {
                    initFailed = true;
                    return false;
                }

                D3D11_BLEND_DESC bd{};
                auto& rt = bd.RenderTarget[0];
                rt.BlendEnable           = TRUE;
                rt.SrcBlend              = D3D11_BLEND_SRC_ALPHA;
                rt.DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
                rt.BlendOp               = D3D11_BLEND_OP_ADD;
                rt.SrcBlendAlpha         = D3D11_BLEND_ONE;
                rt.DestBlendAlpha        = D3D11_BLEND_INV_SRC_ALPHA;
                rt.BlendOpAlpha          = D3D11_BLEND_OP_ADD;
                rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED |
                                           D3D11_COLOR_WRITE_ENABLE_GREEN |
                                           D3D11_COLOR_WRITE_ENABLE_BLUE;
                if (FAILED(dev->CreateBlendState(&bd, &blend))) {
                    initFailed = true;
                    return false;
                }

                D3D11_DEPTH_STENCIL_DESC dsd{};
                dsd.DepthEnable    = FALSE;
                dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
                dsd.StencilEnable  = FALSE;
                if (FAILED(dev->CreateDepthStencilState(&dsd, &depthOff))) {
                    initFailed = true;
                    return false;
                }

                D3D11_RASTERIZER_DESC rsd{};
                rsd.FillMode        = D3D11_FILL_SOLID;
                rsd.CullMode        = D3D11_CULL_NONE;
                rsd.ScissorEnable   = FALSE;
                rsd.DepthClipEnable = FALSE;
                if (FAILED(dev->CreateRasterizerState(&rsd, &raster))) {
                    initFailed = true;
                    return false;
                }

                D3D11_SAMPLER_DESC sd{};
                sd.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                sd.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
                sd.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
                sd.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
                sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
                sd.MaxLOD         = D3D11_FLOAT32_MAX;
                if (FAILED(dev->CreateSamplerState(&sd, &linearClamp))) {
                    initFailed = true;
                    return false;
                }

                ready = true;
                Log("expanded_movesets_ui: D3D11 sprite overlay renderer ready");
                return true;
            }

            void SyncAtlasTexture()
            {
                AcquireSRWLockShared(&gAssetLock);
                const uint32_t gen = gAtlasGeneration;
                const bool needUpload = (gen != 0 && (gen != uploadedAtlasGen || !atlasSrv)) && !gAtlasPixels.empty();
                uint32_t w = 0, h = 0;
                std::vector<uint8_t> pixelsCopy;
                if (needUpload) {
                    w = gAtlasW;
                    h = gAtlasH;
                    pixelsCopy = gAtlasPixels;
                }
                ReleaseSRWLockShared(&gAssetLock);

                if (!needUpload) return;

                D3D11_TEXTURE2D_DESC td{};
                td.Width            = w;
                td.Height           = h;
                td.MipLevels        = 1;
                td.ArraySize        = 1;
                td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage            = D3D11_USAGE_IMMUTABLE;
                td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

                D3D11_SUBRESOURCE_DATA sub{ pixelsCopy.data(), w * 4u, 0 };
                ComPtr<ID3D11Texture2D> tex;
                ComPtr<ID3D11ShaderResourceView> srv;
                if (SUCCEEDED(device->CreateTexture2D(&td, &sub, &tex)) &&
                    SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv))) {
                    atlasTex = std::move(tex);
                    atlasSrv = std::move(srv);
                    uploadedAtlasGen = gen;
                }
            }

            void SyncTextTexture(ID3D11DeviceContext* ctx, const ExpandedMovesetsUiState& st,
                                 uint32_t texW, uint32_t slotH, float scale, bool includeFallbackBadges)
            {
                TextCacheKey key{};
                BuildTextCacheKey(key, st, texW, slotH, includeFallbackBadges);
                if (hasTextKey && textSrv && std::memcmp(&key, &lastTextKey, sizeof(key)) == 0) {
                    return;
                }

                std::string family;
                AcquireSRWLockShared(&gAssetLock);
                family = gFontFamily;
                ReleaseSRWLockShared(&gAssetLock);

                std::vector<uint8_t> rgba;
                if (!RasterizeTextSlots(key, family, scale, rgba)) return;

                const uint32_t texH = slotH * kTextSlots;
                if (!textTex || !textSrv || textTexW != texW || textTexH != texH) {
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width            = texW;
                    td.Height           = texH;
                    td.MipLevels        = 1;
                    td.ArraySize        = 1;
                    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
                    td.SampleDesc.Count = 1;
                    td.Usage            = D3D11_USAGE_DEFAULT;
                    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

                    D3D11_SUBRESOURCE_DATA sub{ rgba.data(), texW * 4u, 0 };
                    ComPtr<ID3D11Texture2D> tex;
                    ComPtr<ID3D11ShaderResourceView> srv;
                    if (FAILED(device->CreateTexture2D(&td, &sub, &tex)) ||
                        FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv))) {
                        return;
                    }
                    textTex  = std::move(tex);
                    textSrv  = std::move(srv);
                    textTexW = texW;
                    textTexH = texH;
                } else {
                    ctx->UpdateSubresource(textTex.Get(), 0, nullptr, rgba.data(), texW * 4u, 0);
                }

                lastTextKey = key;
                hasTextKey = true;
            }

            void SyncNpcTextTexture(ID3D11DeviceContext* ctx, const NpcInteractUiSnapshot& st,
                                    uint32_t texW, uint32_t slotH, float scale, bool embedPills)
            {
                NpcTextCacheKey key{};
                BuildNpcTextCacheKey(key, st, texW, slotH, embedPills);
                if (hasNpcKey && npcTextSrv && std::memcmp(&key, &lastNpcKey, sizeof(key)) == 0) {
                    return;
                }

                std::string family;
                AcquireSRWLockShared(&gAssetLock);
                family = gFontFamily;
                ReleaseSRWLockShared(&gAssetLock);

                std::vector<uint8_t> rgba;
                if (!RasterizeNpcInteractSlots(key, family, scale, rgba)) return;

                const uint32_t texH = slotH * kNpcTextSlots;
                if (!npcTextTex || !npcTextSrv || npcTextTexW != texW || npcTextTexH != texH) {
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width            = texW;
                    td.Height           = texH;
                    td.MipLevels        = 1;
                    td.ArraySize        = 1;
                    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
                    td.SampleDesc.Count = 1;
                    td.Usage            = D3D11_USAGE_DEFAULT;
                    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

                    D3D11_SUBRESOURCE_DATA sub{ rgba.data(), texW * 4u, 0 };
                    ComPtr<ID3D11Texture2D> tex;
                    ComPtr<ID3D11ShaderResourceView> srv;
                    if (FAILED(device->CreateTexture2D(&td, &sub, &tex)) ||
                        FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv))) {
                        return;
                    }
                    npcTextTex  = std::move(tex);
                    npcTextSrv  = std::move(srv);
                    npcTextTexW = texW;
                    npcTextTexH = texH;
                } else {
                    ctx->UpdateSubresource(npcTextTex.Get(), 0, nullptr, rgba.data(), texW * 4u, 0);
                }

                lastNpcKey = key;
                hasNpcKey = true;
            }

            void DrawQuad(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* srv,
                          float screenW, float screenH,
                          float x, float y, float w, float h,
                          float u0, float v0, float u1, float v1,
                          float r, float g, float b, float a,
                          float modeType = 0.0f, float arcFill = 1.0f)
            {
                if (!srv || w <= 0.0f || h <= 0.0f || a <= 0.001f) return;

                QuadCB cb{};
                cb.rectNdc[0] = (x / screenW) * 2.0f - 1.0f;
                cb.rectNdc[1] = 1.0f - (y / screenH) * 2.0f;
                cb.rectNdc[2] = (w / screenW) * 2.0f;
                cb.rectNdc[3] = (h / screenH) * 2.0f;
                cb.uvRect[0]  = u0;
                cb.uvRect[1]  = v0;
                cb.uvRect[2]  = u1;
                cb.uvRect[3]  = v1;
                cb.tint[0]    = r;
                cb.tint[1]    = g;
                cb.tint[2]    = b;
                cb.tint[3]    = a;
                cb.mode[0]    = modeType;
                cb.mode[1]    = arcFill;

                ctx->UpdateSubresource(quadCb.Get(), 0, nullptr, &cb, 0, 0);
                ctx->PSSetShaderResources(0, 1, &srv);
                ctx->Draw(4, 0);
            }
        };

        bool LookupSprite(const char* name, SpriteRect& out)
        {
            if (!name || !name[0]) return false;
            AcquireSRWLockShared(&gAssetLock);
            auto it = gSprites.find(name);
            const bool found = (it != gSprites.end());
            if (found) out = it->second;
            ReleaseSRWLockShared(&gAssetLock);
            return found;
        }
    } // namespace

    // =========================================================================
    // Public API
    // =========================================================================

    void InitExpandedMovesetsUi(const char* modDir)
    {
        AcquireSRWLockShared(&gAssetLock);
        const bool alreadyInit = gAssetsInitialized && (gAtlasGeneration != 0 || gPrivateFontLoaded);
        ReleaseSRWLockShared(&gAssetLock);
        if (alreadyInit) return;

        // 1. Locate and load opg_ui.sdui sprite atlas
        std::vector<std::string> atlasCandidates;
        if (modDir && modDir[0]) {
            atlasCandidates.push_back(JoinPath(modDir, "opg_ui.sdui"));
            atlasCandidates.push_back(JoinPath(modDir, "build\\opg_ui.sdui"));
        }
        atlasCandidates.emplace_back("sdmod\\mods\\expanded_movesets\\opg_ui.sdui");
        atlasCandidates.emplace_back("sdmod\\mods\\expanded_movesets\\build\\opg_ui.sdui");

        bool atlasLoaded = false;
        for (const auto& candidate : atlasCandidates) {
            if (!FileExists(candidate)) continue;
            if (LoadSduiAtlasFile(candidate)) {
                atlasLoaded = true;
                break;
            }
        }
        if (!atlasLoaded) {
            Log("expanded_movesets_ui: opg_ui.sdui not found (will use text-only fallback until present)");
        }

        // 2. Locate and privately register robin_pro_bold.ttf (fallback: Bahnschrift -> Segoe UI)
        std::vector<std::string> fontCandidates;
        if (modDir && modDir[0]) {
            fontCandidates.push_back(JoinPath(modDir, "robin_pro_bold.ttf"));
            fontCandidates.push_back(JoinPath(modDir, "build\\robin_pro_bold.ttf"));
        }
        fontCandidates.emplace_back("sdmod\\mods\\expanded_movesets\\robin_pro_bold.ttf");
        fontCandidates.emplace_back("sdmod\\mods\\expanded_movesets\\build\\robin_pro_bold.ttf");

        std::string resolvedFamily;
        bool loadedPrivate = false;
        for (const auto& candidate : fontCandidates) {
            if (!FileExists(candidate)) continue;
            if (AddFontResourceExA(candidate.c_str(), FR_PRIVATE, nullptr) > 0) {
                loadedPrivate = true;
                resolvedFamily = ExtractTtfFamilyName(candidate);
                if (resolvedFamily.empty()) resolvedFamily = "Robin Pro";
                Log("expanded_movesets_ui: loaded private font %s (family '%s')",
                    candidate.c_str(), resolvedFamily.c_str());
                break;
            }
        }

        if (resolvedFamily.empty()) {
            if (IsGdiFontAvailable("Bahnschrift")) {
                resolvedFamily = "Bahnschrift";
            } else {
                resolvedFamily = "Segoe UI";
            }
            Log("expanded_movesets_ui: robin_pro_bold.ttf not found, falling back to '%s'",
                resolvedFamily.c_str());
        }

        AcquireSRWLockExclusive(&gAssetLock);
        gFontFamily = std::move(resolvedFamily);
        gPrivateFontLoaded = loadedPrivate;
        gAssetsInitialized = true;
        ReleaseSRWLockExclusive(&gAssetLock);
    }

    void SetNpcInteractUi(const NpcInteractUiSnapshot& snapshot)
    {
        NpcInteractUiSnapshot sanitized = snapshot;
        sanitized.header[sizeof(sanitized.header) - 1] = '\0';
        sanitized.greetLabel[sizeof(sanitized.greetLabel) - 1] = '\0';
        sanitized.antagLabel[sizeof(sanitized.antagLabel) - 1] = '\0';
        sanitized.defuseLabel[sizeof(sanitized.defuseLabel) - 1] = '\0';
        sanitized.moodLevel  = std::clamp(sanitized.moodLevel, 0, 5);
        sanitized.flashAlpha = std::clamp(sanitized.flashAlpha, 0.0f, 1.0f);

        AcquireSRWLockExclusive(&gStateLock);
        gNpcInteractState = sanitized;
        ReleaseSRWLockExclusive(&gStateLock);
    }

    void PublishExpandedMovesetsUi(const ExpandedMovesetsUiState& state)
    {
        ExpandedMovesetsUiState sanitized = state;
        if (sanitized.promptCount > 5) sanitized.promptCount = 5;
        for (uint8_t i = 0; i < 5; ++i) {
            sanitized.prompts[i].label[31] = '\0';
        }
        sanitized.clinchLabel[31] = '\0';
        sanitized.clinchProgress = std::clamp(sanitized.clinchProgress, 0.0f, 1.0f);
        sanitized.hitmarkerAlpha = std::clamp(sanitized.hitmarkerAlpha, 0.0f, 1.0f);
        sanitized.lockScreenX    = std::clamp(sanitized.lockScreenX, -0.25f, 1.25f);
        sanitized.lockScreenY    = std::clamp(sanitized.lockScreenY, -0.25f, 1.25f);
        sanitized.lockHalfW      = std::clamp(sanitized.lockHalfW, 0.015f, 0.25f);
        sanitized.lockHalfH      = std::clamp(sanitized.lockHalfH, 0.008f, 0.18f);

        AcquireSRWLockExclusive(&gStateLock);
        gPublishedState = sanitized;
        ReleaseSRWLockExclusive(&gStateLock);
    }

    void RenderExpandedMovesetsUi(IDXGISwapChain* chain)
    {
        if (!chain) return;
        auto* mainChain = *reinterpret_cast<IDXGISwapChain**>(Base() + kMainSwapChainRva);
        if (chain != mainChain) return;

        ExpandedMovesetsUiState st{};
        NpcInteractUiSnapshot npcSt{};
        AcquireSRWLockShared(&gStateLock);
        st    = gPublishedState;
        npcSt = gNpcInteractState;
        ReleaseSRWLockShared(&gStateLock);

        const bool hasPromptsRaw  = st.visible && st.promptCount > 0;
        const bool hasClinch      = st.clinchActive;
        const bool hasHit         = st.hitmarkerAlpha > 0.01f;
        const bool hasLock        = st.lockActive;
        const bool hasNpcInteract = npcSt.active && !hasClinch && !st.combatBusy;
        const bool hasPrompts     = hasPromptsRaw && !hasNpcInteract;
        if (!hasPrompts && !hasClinch && !hasHit && !hasLock && !hasNpcInteract) return;

        ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) || !backBuffer) return;

        D3D11_TEXTURE2D_DESC backDesc{};
        backBuffer->GetDesc(&backDesc);
        if (backDesc.Width < 320 || backDesc.Height < 240) return;

        ComPtr<ID3D11Device> device;
        backBuffer->GetDevice(&device);
        if (!device) return;

        static OpgOverlayRenderer renderer;
        if (!renderer.EnsureInit(device.Get())) return;
        renderer.SyncAtlasTexture();

        ComPtr<ID3D11DeviceContext> ctx;
        device->GetImmediateContext(&ctx);
        if (!ctx) return;

        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(device->CreateRenderTargetView(backBuffer.Get(), nullptr, &rtv)) || !rtv) return;

        const float W = static_cast<float>(backDesc.Width);
        const float H = static_cast<float>(backDesc.Height);
        const float scale = std::clamp(H / 1080.0f, 0.75f, 2.0f);

        // Update cached transparent text texture ONLY when strings/flags/resolution change
        const uint32_t textSlotW = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(420.0f * scale)), 320, 840));
        const uint32_t textSlotH = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(38.0f * scale)), 28, 76));
        const bool hasAtlas = (renderer.atlasSrv != nullptr);
        if (hasPrompts || (hasClinch && st.clinchLabel[0])) {
            renderer.SyncTextTexture(ctx.Get(), st, textSlotW, textSlotH, scale, !hasAtlas);
        }
        const bool npcUsePadSprites = hasNpcInteract && npcSt.usingGamepad && hasAtlas;
        if (hasNpcInteract) {
            renderer.SyncNpcTextTexture(ctx.Get(), npcSt, textSlotW, textSlotH, scale, !npcUsePadSprites);
        }

        // Wall-clock animation phase for soft pulses
        static const ULONGLONG kStartTick = GetTickCount64();
        const float timeSec = static_cast<float>(GetTickCount64() - kStartTick) * 0.001f;

        // Save all touched D3D11 pipeline state and restore cleanly on scope exit
        D3D11StateBackup savedState(ctx.Get());

        const D3D11_VIEWPORT vp{ 0.0f, 0.0f, W, H, 0.0f, 1.0f };
        const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        ctx->OMSetBlendState(renderer.blend.Get(), blendFactor, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(renderer.depthOff.Get(), 0);
        ctx->RSSetState(renderer.raster.Get());
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(renderer.vs.Get(), nullptr, 0);
        ctx->PSSetShader(renderer.ps.Get(), nullptr, 0);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0);
        ctx->DSSetShader(nullptr, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, renderer.quadCb.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, renderer.quadCb.GetAddressOf());
        ctx->PSSetSamplers(0, 1, renderer.linearClamp.GetAddressOf());

        ID3D11ShaderResourceView* atlasSrv = renderer.atlasSrv.Get();
        ID3D11ShaderResourceView* textSrv  = renderer.textSrv.Get();

        SpriteRect glowRect{};
        const bool hasGlow = hasAtlas && LookupSprite("ring_glow", glowRect);

        // ---------------------------------------------------------------------
        // 0. 3D-Projected Ground Lock-On Circle under Locked Enemy (`lock_ring`)
        // ---------------------------------------------------------------------
        if (hasLock && hasAtlas) {
            SpriteRect lockRect{};
            if (LookupSprite("lock_ring", lockRect) || LookupSprite("ring_outer", lockRect)) {
                const float pulse = st.lockThreat
                    ? (0.70f + 0.30f * std::sin(timeSec * 10.0f))
                    : (0.90f + 0.10f * std::sin(timeSec * 3.0f));
                const float cx = st.lockScreenX * W;
                const float cy = st.lockScreenY * H;
                const float rw = st.lockHalfW * 2.0f * W * (st.lockThreat ? (1.0f + 0.06f * pulse) : 1.0f);
                const float rh = st.lockHalfH * 2.0f * H * (st.lockThreat ? (1.0f + 0.06f * pulse) : 1.0f);

                // Soft outer ground glow halo
                if (hasGlow) {
                    const float gw = rw * 1.24f;
                    const float gh = rh * 1.24f;
                    const float gr = st.lockThreat ? 1.0f : (st.lockBehind ? 0.55f : 1.0f);
                    const float gg = st.lockThreat ? 0.35f : (st.lockBehind ? 0.90f : 0.88f);
                    const float gb = st.lockThreat ? 0.18f : (st.lockBehind ? 1.0f : 0.45f);
                    renderer.DrawQuad(
                        ctx.Get(), atlasSrv, W, H,
                        cx - gw * 0.5f, cy - gh * 0.5f, gw, gh,
                        glowRect.u0, glowRect.v0, glowRect.u1, glowRect.v1,
                        gr, gg, gb, (st.lockThreat ? 0.58f : 0.34f) * pulse);
                }

                // Ground drop shadow for crisp visibility on bright pavement
                const float sh = 2.0f * scale;
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    cx - rw * 0.5f, cy - rh * 0.5f + sh, rw, rh,
                    lockRect.u0, lockRect.v0, lockRect.u1, lockRect.v1,
                    0.0f, 0.0f, 0.0f, 0.50f);

                // Crisp perspective-foreshortened lock-on ring (red-gold if enemy swinging, cyan-gold if behind, crisp white-gold otherwise)
                const float lr = st.lockThreat ? 1.0f : (st.lockBehind ? 0.68f : 1.0f);
                const float lg = st.lockThreat ? 0.38f : (st.lockBehind ? 0.95f : 0.96f);
                const float lb = st.lockThreat ? 0.22f : (st.lockBehind ? 1.0f : 0.82f);
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    cx - rw * 0.5f, cy - rh * 0.5f, rw, rh,
                    lockRect.u0, lockRect.v0, lockRect.u1, lockRect.v1,
                    lr, lg, lb, 0.92f);
            }
        }

        // ---------------------------------------------------------------------
        // A. Bottom-Right Floating OPG `hud_input_hint` Strip (ZERO box!)
        // ---------------------------------------------------------------------
        if (hasPrompts) {
            const float rightEdge = W - 44.0f * scale;
            const float baseY     = H - 56.0f * scale;
            const float rowPitch  = 38.0f * scale;
            const float iconH     = 30.0f * scale;
            const float textGap   = 10.0f * scale;
            const float highlightPulse = 0.55f + 0.45f * std::sin(timeSec * 8.0f);
            const uint8_t count = (std::min)(st.promptCount, static_cast<uint8_t>(5));

            for (uint8_t i = 0; i < count; ++i) {
                const auto& prompt = st.prompts[i];
                const float cy = baseY - static_cast<float>(i) * rowPitch;

                float iconW = 0.0f;
                SpriteRect iconRect{};
                const char* sprName = SpriteNameForIcon(prompt.icon, st.usingGamepad);
                const bool hasIcon = hasAtlas && sprName && LookupSprite(sprName, iconRect);

                if (hasIcon) {
                    const float aspect = static_cast<float>(iconRect.w) / static_cast<float>(iconRect.h);
                    iconW = std::clamp(iconH * aspect, iconH * 0.65f, iconH * 2.25f);
                    const float iconX = rightEdge - iconW;
                    const float iconY = cy - iconH * 0.5f;

                    // Warm gold pulsing halo behind highlighted prompts (e.g. Parry Counter window!)
                    if (prompt.highlight && hasGlow) {
                        const float haloSize = (std::max)(iconW, iconH) * (1.85f + 0.20f * highlightPulse);
                        const float haloCx   = iconX + iconW * 0.5f;
                        renderer.DrawQuad(
                            ctx.Get(), atlasSrv, W, H,
                            haloCx - haloSize * 0.5f, cy - haloSize * 0.5f, haloSize, haloSize,
                            glowRect.u0, glowRect.v0, glowRect.u1, glowRect.v1,
                            1.0f, 0.85f, 0.35f, 0.42f + 0.48f * highlightPulse);
                    }

                    // Soft dark drop shadow beneath monochrome icon for daylight legibility
                    const float shOff = 1.5f * scale;
                    renderer.DrawQuad(
                        ctx.Get(), atlasSrv, W, H,
                        iconX + shOff, iconY + shOff, iconW, iconH,
                        iconRect.u0, iconRect.v0, iconRect.u1, iconRect.v1,
                        0.0f, 0.0f, 0.0f, 0.48f);

                    // Crisp OPG monochrome button icon (warm gold tint when highlighted)
                    const float tr = 1.0f;
                    const float tg = prompt.highlight ? 0.94f : 1.0f;
                    const float tb = prompt.highlight ? 0.72f : 1.0f;
                    renderer.DrawQuad(
                        ctx.Get(), atlasSrv, W, H,
                        iconX, iconY, iconW, iconH,
                        iconRect.u0, iconRect.v0, iconRect.u1, iconRect.v1,
                        tr, tg, tb, 0.96f);
                }

                // Floating right-aligned Robin Pro Bold text label immediately left of icon
                if (textSrv && (prompt.label[0] || !hasAtlas)) {
                    const float slotW = static_cast<float>(renderer.textTexW);
                    const float slotH = static_cast<float>(textSlotH);
                    const float labelRight = hasIcon ? (rightEdge - iconW - textGap) : rightEdge;
                    const float labelX = std::floor(labelRight - slotW + 8.0f * scale);
                    const float labelY = std::floor(cy - slotH * 0.5f);
                    const float v0 = static_cast<float>(i) / static_cast<float>(kTextSlots);
                    const float v1 = static_cast<float>(i + 1u) / static_cast<float>(kTextSlots);
                    renderer.DrawQuad(
                        ctx.Get(), textSrv, W, H,
                        labelX, labelY, slotW, slotH,
                        0.0f, v0, 1.0f, v1,
                        1.0f, 1.0f, 1.0f, 0.98f);
                }
            }
        }

        // ---------------------------------------------------------------------
        // A2. Bottom-Right OPG NPC Greet / Antagonize / Defuse Prompt Stack
        //     (shown only when Expanded Movesets is not showing combat/clinch prompts)
        // ---------------------------------------------------------------------
        if (hasNpcInteract && renderer.npcTextSrv) {
            const float rightEdge = W - 44.0f * scale;
            const float baseY     = H - 56.0f * scale;
            const float rowPitch  = 38.0f * scale;
            const float iconH     = 30.0f * scale;
            const float textGap   = 10.0f * scale;
            const float slotW     = static_cast<float>(renderer.npcTextTexW);
            const float slotH     = static_cast<float>(textSlotH);
            ID3D11ShaderResourceView* npcSrv = renderer.npcTextSrv.Get();

            // Build visible action rows bottom-to-top: [Defuse (if active)] -> [Antagonize] -> [Greet]
            // Header sits cleanly right above the top action row!
            int activeRows[3]{};
            int rowCount = 0;
            if (npcSt.canDefuse && npcSt.defuseLabel[0])       activeRows[rowCount++] = 2; // Defuse (bottom)
            if (npcSt.canAntagonize && npcSt.antagLabel[0])    activeRows[rowCount++] = 1; // Antagonize (middle)
            if (npcSt.canGreet && npcSt.greetLabel[0])         activeRows[rowCount++] = 0; // Greet (top)

            static constexpr const char* kPadSpr[3] = { "pad_y", "pad_x", "pad_b" };

            for (int r = 0; r < rowCount; ++r) {
                const int actionIdx = activeRows[r]; // 0=Greet, 1=Antag, 2=Defuse
                const uint32_t texSlot = static_cast<uint32_t>(actionIdx + 1);
                const float cy = baseY - static_cast<float>(r) * rowPitch;
                const bool isFlash = (npcSt.flashSlot == actionIdx && npcSt.flashAlpha > 0.01f);
                const float fa = isFlash ? npcSt.flashAlpha : 0.0f;

                float rowAlpha = npcSt.coolingDown ? 0.54f : 0.96f;
                if (isFlash) rowAlpha = (std::max)(rowAlpha, 0.98f);
                const float tr = 1.0f;
                const float tg = isFlash ? (1.0f - 0.07f * fa) : 1.0f;
                const float tb = isFlash ? (1.0f - 0.34f * fa) : 1.0f;

                float iconW = 0.0f;
                SpriteRect padRect{};
                const bool drawPadIcon = npcUsePadSprites && LookupSprite(kPadSpr[actionIdx], padRect);
                const float pillCenterX = drawPadIcon
                    ? (rightEdge - iconH * 0.5f)
                    : (rightEdge - 14.0f * scale);

                // Warm gold bloom behind the pressed keycap
                if (isFlash && hasGlow) {
                    const float haloSz = (46.0f + 10.0f * fa) * scale;
                    renderer.DrawQuad(
                        ctx.Get(), atlasSrv, W, H,
                        pillCenterX - haloSz * 0.5f, cy - haloSz * 0.5f, haloSz, haloSz,
                        glowRect.u0, glowRect.v0, glowRect.u1, glowRect.v1,
                        1.0f, 0.86f, 0.38f, 0.78f * fa);
                }

                if (drawPadIcon) {
                    const float aspect = static_cast<float>(padRect.w) / static_cast<float>(padRect.h);
                    iconW = std::clamp(iconH * aspect, iconH * 0.70f, iconH * 1.50f);
                    const float iconX = rightEdge - iconW;
                    const float iconY = cy - iconH * 0.5f;
                    const float shOff = 1.5f * scale;
                    renderer.DrawQuad(
                        ctx.Get(), atlasSrv, W, H,
                        iconX + shOff, iconY + shOff, iconW, iconH,
                        padRect.u0, padRect.v0, padRect.u1, padRect.v1,
                        0.0f, 0.0f, 0.0f, 0.48f * rowAlpha);
                    renderer.DrawQuad(
                        ctx.Get(), atlasSrv, W, H,
                        iconX, iconY, iconW, iconH,
                        padRect.u0, padRect.v0, padRect.u1, padRect.v1,
                        tr, tg, tb, rowAlpha);
                }

                const float labelRight = drawPadIcon ? (rightEdge - iconW - textGap) : rightEdge;
                const float labelX = std::floor(labelRight - slotW + 8.0f * scale);
                const float labelY = std::floor(cy - slotH * 0.5f);
                const float v0 = static_cast<float>(texSlot) / static_cast<float>(kNpcTextSlots);
                const float v1 = static_cast<float>(texSlot + 1u) / static_cast<float>(kNpcTextSlots);
                renderer.DrawQuad(
                    ctx.Get(), npcSrv, W, H,
                    labelX, labelY, slotW, slotH,
                    0.0f, v0, 1.0f, v1,
                    tr, tg, tb, rowAlpha);
            }

            // Header bar (mood label + thin mood-tinted accent rule) directly above top prompt row
            if (npcSt.header[0]) {
                const float hdrCy = baseY - static_cast<float>(rowCount) * rowPitch + 4.0f * scale;
                const float hdrX  = std::floor(rightEdge - slotW + 8.0f * scale);
                const float hdrY  = std::floor(hdrCy - slotH * 0.5f);
                const float v0    = 0.0f;
                const float v1    = 1.0f / static_cast<float>(kNpcTextSlots);
                renderer.DrawQuad(
                    ctx.Get(), npcSrv, W, H,
                    hdrX, hdrY, slotW, slotH,
                    0.0f, v0, 1.0f, v1,
                    1.0f, 1.0f, 1.0f, 0.96f);
            }
        }

        // ---------------------------------------------------------------------
        // B. Radial `MeterMicrogame` Grapple Clinch Ring
        // ---------------------------------------------------------------------
        if (hasClinch) {
            const float cx = W * 0.5f;
            const float cy = H * 0.78f;
            const float ringSize = 92.0f * scale;
            const float prog = std::clamp(st.clinchProgress, 0.0f, 1.0f);
            const float pulse = 0.65f + 0.35f * std::sin(timeSec * (st.clinchDanger ? 12.0f : 6.5f));
            const float arcR = 1.0f;
            const float arcG = st.clinchDanger ? 0.34f : 0.90f;
            const float arcB = st.clinchDanger ? 0.20f : 0.48f;

            // 1. Outer track ring (`ring_outer`)
            SpriteRect outerRect{};
            if (hasAtlas && LookupSprite("ring_outer", outerRect)) {
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    cx - ringSize * 0.5f, cy - ringSize * 0.5f, ringSize, ringSize,
                    outerRect.u0, outerRect.v0, outerRect.u1, outerRect.v1,
                    1.0f, st.clinchDanger ? 0.72f : 1.0f, st.clinchDanger ? 0.62f : 1.0f, 0.85f);
            }

            // 2. Pulsing warm gold (or red-orange danger) glow scaled by clinchProgress (`ring_glow`)
            if (hasGlow) {
                const float glowSize = ringSize * (0.94f + 0.24f * (st.clinchDanger ? (1.0f - prog) : prog));
                const float glowAlpha = (0.30f + 0.55f * (st.clinchDanger ? 0.85f : prog)) * pulse;
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    cx - glowSize * 0.5f, cy - glowSize * 0.5f, glowSize, glowSize,
                    glowRect.u0, glowRect.v0, glowRect.u1, glowRect.v1,
                    arcR, arcG, arcB, glowAlpha);
            }

            // 3. Radial progress arc (`ring_arc`, clockwise fill from 12 o'clock)
            SpriteRect arcRect{};
            if (hasAtlas && prog > 0.005f && LookupSprite("ring_arc", arcRect)) {
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    cx - ringSize * 0.5f, cy - ringSize * 0.5f, ringSize, ringSize,
                    arcRect.u0, arcRect.v0, arcRect.u1, arcRect.v1,
                    arcR, arcG, arcB, 0.95f,
                    1.0f, prog);
            }

            // 4. Centered clinch button icon inside the ring
            SpriteRect cIconRect{};
            const char* cSprName = SpriteNameForIcon(st.clinchIcon, st.usingGamepad);
            if (hasAtlas && cSprName && LookupSprite(cSprName, cIconRect)) {
                const float baseH = 34.0f * scale;
                const float aspect = static_cast<float>(cIconRect.w) / static_cast<float>(cIconRect.h);
                float drawW = baseH * aspect;
                float drawH = baseH;
                const float maxInner = ringSize * 0.56f;
                if (drawW > maxInner) {
                    const float shrink = maxInner / drawW;
                    drawW *= shrink;
                    drawH *= shrink;
                }
                const float ix = cx - drawW * 0.5f;
                const float iy = cy - drawH * 0.5f;
                const float shOff = 1.5f * scale;
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    ix + shOff, iy + shOff, drawW, drawH,
                    cIconRect.u0, cIconRect.v0, cIconRect.u1, cIconRect.v1,
                    0.0f, 0.0f, 0.0f, 0.52f);
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    ix, iy, drawW, drawH,
                    cIconRect.u0, cIconRect.v0, cIconRect.u1, cIconRect.v1,
                    1.0f, 1.0f, 1.0f, 0.98f);
            }

            // 5. Floating clinch label ("FRONT CLINCH" / "REAR GRAB") right below the ring
            if (textSrv && st.clinchLabel[0]) {
                const float slotW = static_cast<float>(renderer.textTexW);
                const float slotH = static_cast<float>(textSlotH);
                const float lx = std::floor(cx - slotW * 0.5f);
                const float ly = std::floor(cy + ringSize * 0.5f + 2.0f * scale);
                const float v0 = 5.0f / static_cast<float>(kTextSlots);
                const float v1 = 6.0f / static_cast<float>(kTextSlots);
                renderer.DrawQuad(
                    ctx.Get(), textSrv, W, H,
                    lx, ly, slotW, slotH,
                    0.0f, v0, 1.0f, v1,
                    1.0f, 1.0f, 1.0f, 0.96f);
            }
        }

        // ---------------------------------------------------------------------
        // C. Center-Screen Impact Hitmarker (`hitmarker`)
        // ---------------------------------------------------------------------
        if (hasHit && hasAtlas) {
            SpriteRect hitRect{};
            if (LookupSprite("hitmarker", hitRect)) {
                const float alpha = std::clamp(st.hitmarkerAlpha, 0.0f, 1.0f);
                const float baseSz = (st.hitmarkerHeavy ? 40.0f : 36.0f) * scale;
                const float hitSz = baseSz * (0.94f + 0.14f * alpha);
                const float hx = W * 0.5f - hitSz * 0.5f;
                const float hy = H * 0.5f - hitSz * 0.5f;
                const float shOff = 1.0f * scale;

                // Subtle shadow for visibility over bright sky/lights
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    hx + shOff, hy + shOff, hitSz, hitSz,
                    hitRect.u0, hitRect.v0, hitRect.u1, hitRect.v1,
                    0.0f, 0.0f, 0.0f, alpha * 0.42f);

                // Crisp white for normal strikes, warm red-gold for heavy/KO slams
                const float hr = 1.0f;
                const float hg = st.hitmarkerHeavy ? 0.38f : 1.0f;
                const float hb = st.hitmarkerHeavy ? 0.20f : 1.0f;
                renderer.DrawQuad(
                    ctx.Get(), atlasSrv, W, H,
                    hx, hy, hitSz, hitSz,
                    hitRect.u0, hitRect.v0, hitRect.u1, hitRect.v1,
                    hr, hg, hb, alpha * (st.hitmarkerHeavy ? 0.98f : 0.90f));
            }
        }
    }
}
