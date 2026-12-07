#include "spawnmenu.hh"
#include "content.hh"
#include "incheon_render.hh"
#include "incheon_intro.hh"
#include "infantryai.hh"
#include "expanded_movesets.hh"
#include "expanded_movesets_ui.hh"
#include "modmenu.hh"
#include "spatch.hh"
#include "log.hh"
#include "game.hh"
#include "../third_party/minhook/MinHook.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <windows.h>
#include <cstdio>
#include <cstring>

namespace sdmod
{
    static constexpr COLORREF kBackground = RGB(19, 21, 22);
    static constexpr COLORREF kAccent = RGB(238, 187, 103);
    static constexpr COLORREF kWhite = RGB(249, 239, 220);
    static constexpr COLORREF kMuted = RGB(182, 172, 156);

    using InputMessage = LRESULT(__fastcall*)(HWND, UINT, WPARAM, LPARAM);
    static InputMessage gInputMessage;

    static LRESULT __fastcall HookInputMessage(HWND window, UINT msg, WPARAM key, LPARAM data)
    {
        const bool intro = IncheonIntroActive();
        if (intro && msg == WM_KEYDOWN && key == VK_RETURN) {
            SkipIncheonIntro();
            return 1;
        }
        if (intro && (msg == WM_KEYDOWN || msg == WM_CHAR || msg == WM_LBUTTONDOWN ||
            msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_MOUSEWHEEL)) return 1;
        if (ExpandedMovesetsOnInput(window, msg, key, data)) return 1;
        return gInputMessage(window, msg, key, data);
    }

    static void Fill(HDC dc, int x, int y, int width, int height, COLORREF color)
    {
        RECT box{ x, y, x + width, y + height };
        SetDCBrushColor(dc, color);
        FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    static void Label(HDC dc, const char* label, int x, int y, int width, COLORREF color)
    {
        RECT box{ x, y, x + width, y + 25 };
        SetTextColor(dc, color);
        DrawTextA(dc, label, -1, &box, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    using Microsoft::WRL::ComPtr;
    using Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
    static Present gPresent;

    static void RenderInfantryHud(IDXGISwapChain* chain)
    {
        if (chain != *reinterpret_cast<IDXGISwapChain**>(Base() + 0x2439B10)) return;
        InfantryAIHudInfo info{};
        GetInfantryAIHudInfo(info);
        if (!info.visible) return;

        ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) return;
        D3D11_TEXTURE2D_DESC back{};
        backBuffer->GetDesc(&back);
        constexpr UINT w = 480, h = 76, margin = 24;
        if (back.Width < w + margin || back.Height < h + margin || back.SampleDesc.Count != 1) return;
        if (back.Format != DXGI_FORMAT_R8G8B8A8_UNORM && back.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return;

        ComPtr<ID3D11Device> device;
        backBuffer->GetDevice(&device);
        static ComPtr<ID3D11Texture2D> tex;
        static ID3D11Device* texDev = nullptr;
        static DXGI_FORMAT texFmt = DXGI_FORMAT_UNKNOWN;
        static InfantryAIHudInfo last{};
        const bool dirty = !tex || texDev != device.Get() || texFmt != back.Format ||
            memcmp(&last, &info, sizeof(info)) != 0;
        if (dirty) {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -static_cast<LONG>(h);
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            void* pixels = nullptr;
            HDC dc = CreateCompatibleDC(nullptr);
            HBITMAP dib = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
            if (!dib) { if (dc) DeleteDC(dc); return; }
            HGDIOBJ old = SelectObject(dc, dib);
            static HFONT fHdr = CreateFontA(-16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, "Bahnschrift");
            static HFONT fSub = CreateFontA(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, "Segoe UI");
            SetBkMode(dc, TRANSPARENT);
            Fill(dc, 0, 0, w, h, kBackground);
            Fill(dc, 0, 0, w, 3, kAccent);
            HGDIOBJ oldF = SelectObject(dc, fHdr);
            Label(dc, info.orderLine, 12, 8, w - 24, kAccent);
            SelectObject(dc, fSub);
            char counts[128];
            sprintf_s(counts, "Allied: %d (Down:%d Supp:%d)  |  Hostile: %d (Broken:%d Surr:%d)  |  DShK: %d",
                info.alliedTotal, info.alliedDowned, info.alliedSuppressed,
                info.hostileTotal, info.hostileBroken, info.hostileSurrendered, info.emplacements);
            Label(dc, counts, 12, 30, w - 24, kWhite);
            Label(dc, info.statusLine, 12, 50, w - 24, kMuted);
            SelectObject(dc, oldF);
            GdiFlush();
            auto* b = static_cast<uint8_t*>(pixels);
            for (UINT i = 0; i < w * h * 4; i += 4) {
                if (back.Format == DXGI_FORMAT_R8G8B8A8_UNORM) { uint8_t t = b[i]; b[i] = b[i + 2]; b[i + 2] = t; }
                b[i + 3] = 255;
            }
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w; td.Height = h; td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
            td.Format = back.Format; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{ pixels, w * 4, 0 };
            HRESULT hr = device->CreateTexture2D(&td, &sd, tex.ReleaseAndGetAddressOf());
            SelectObject(dc, old); DeleteObject(dib); DeleteDC(dc);
            if (FAILED(hr)) return;
            texDev = device.Get(); texFmt = back.Format; last = info;
        }
        ComPtr<ID3D11DeviceContext> ctx;
        device->GetImmediateContext(&ctx);
        ctx->CopySubresourceRegion(backBuffer.Get(), 0, margin, back.Height - h - margin, 0, tex.Get(), 0, nullptr);
    }

    static HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* chain, UINT interval, UINT flags)
    {
        if (!(flags & DXGI_PRESENT_TEST)) {
            if (chain == *reinterpret_cast<IDXGISwapChain**>(Base() + 0x2439B10)) DrawModMenuThumbnail(chain);
            if ((IncheonWeatherEnabled() || IncheonCapturePending() || IncheonArrivalLoading()) && chain == *reinterpret_cast<IDXGISwapChain**>(Base() + 0x2439B10))
                DrawIncheonWeather(chain);
            if (!IncheonSessionActive()) {
                RenderInfantryHud(chain);
                RenderExpandedMovesetsUi(chain);
            }
            SpatchOnPresent(chain);
        }
        return gPresent(chain, interval, flags);
    }

    bool SendIncheonInputMessage(HWND window, UINT msg, WPARAM key, LPARAM data)
    {
        if (!gInputMessage) return false;
        gInputMessage(window, msg, key, data);
        return true;
    }

    static bool InstallMenuRenderer()
    {
        static constexpr Func kGamePresent = { "Render present wrapper", 0, 0x6A0870, "48 89 5C 24 08 57 48 83 EC 30" };
        if (!Resolve(kGamePresent)) return false;
        auto* chain = *reinterpret_cast<IDXGISwapChain**>(Base() + 0x2439B10);
        if (!chain) return false;
        void* present = (*reinterpret_cast<void***>(chain))[8];
        if (MH_CreateHook(present, reinterpret_cast<void*>(&HookPresent), reinterpret_cast<void**>(&gPresent)) != MH_OK)
            return false;
        if (MH_EnableHook(present) != MH_OK) {
            MH_RemoveHook(present);
            return false;
        }
        static constexpr Func kInput = { "PC window input handler", 0, 0xA3BB40, "4C 89 4C 24 20 55 56 57 41 54 41 55" };
        if (void* input = Resolve(kInput)) {
            if (MH_CreateHook(input, reinterpret_cast<void*>(&HookInputMessage), reinterpret_cast<void**>(&gInputMessage)) != MH_OK ||
                MH_EnableHook(input) != MH_OK) gInputMessage = nullptr;
        }
        Log("spawn menu: Direct3D renderer ready, input capture %s", gInputMessage ? "ready" : "unavailable");
        return true;
    }

    bool EnsureMenuRenderer()
    {
        static bool ready;
        if (!ready) ready = InstallMenuRenderer();
        return ready;
    }

    void SpawnMenuFrame(const SpawnMenuCategory* categories, size_t count, bool inWorld)
    {
        static bool prevF9 = false;
        if (inWorld) EnsureMenuRenderer();
        const bool menuAllowed = inWorld && !IncheonSessionActive();
        if (menuAllowed) {
            InfantryAIHudInfo hud{};
            GetInfantryAIHudInfo(hud);
            if (hud.visible) EnsureMenuRenderer();
        }
        HWND foreground = GetForegroundWindow();
        DWORD pid = 0;
        GetWindowThreadProcessId(foreground, &pid);
        const bool focused = pid == GetCurrentProcessId();
        const bool down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        const bool pressed = menuAllowed && focused && down && !prevF9;
        prevF9 = down;
        if (!pressed) return;

        if (IsNativeSpawnerActive()) {
            CloseNativeSpawner();
        } else if (!IsModMenuActive()) {
            OpenNativeSpawner(categories, count);
        }
    }
}
