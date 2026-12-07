#include "incheon_render.hh"
#include "incheon_intro.hh"
#include "content.hh"
#include "log.hh"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace sdmod
{
    using Microsoft::WRL::ComPtr;
    bool IncheonWorldMapOpen();
    bool IncheonPauseMenuOpen();

    static std::atomic<bool> gWeather{false};
    static std::atomic<ULONGLONG> gArrivalDeadline{0};

    void SetIncheonArrivalLoading(bool active, bool /*freeRoam*/)
    {
        const auto now = GetTickCount64();
        gArrivalDeadline.store(active ? now + 45000 : 0);
    }

    bool IncheonArrivalLoading() { return GetTickCount64() < gArrivalDeadline.load(); }

    static bool DebugCaptureAllowed()
    {
        static const bool allowed = [] {
            char settings[MAX_PATH];
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
            return GetPrivateProfileIntA("debug", "capture_frames", 0, settings) != 0;
        }();
        return allowed;
    }

    static std::atomic<bool> gCapture{false}, gCaptureEnabled{false};
    static std::atomic<const char*> gQuayFrame{nullptr};
    static std::atomic<const char*> gDelayedFrame{nullptr};
    static std::atomic<ULONGLONG> gDelayedFrameAt{0};
    static std::atomic<ULONGLONG> gTitleAt{0};
    static std::atomic<float> gBackBufferW{1920.f}, gBackBufferH{1080.f};

    void IncheonBackBufferSize(float& width, float& height)
    {
        width = gBackBufferW.load(std::memory_order_relaxed);
        height = gBackBufferH.load(std::memory_order_relaxed);
    }
    static SRWLOCK gSnowViewLock = SRWLOCK_INIT;
    static float gSnowCamera[20];

    void SetIncheonSnowView(const float* cameraToWorld, const float* projection)
    {
        AcquireSRWLockExclusive(&gSnowViewLock);
        std::memcpy(gSnowCamera, cameraToWorld, 16 * sizeof(float));
        gSnowCamera[16] = fabsf(projection[0]);
        gSnowCamera[17] = fabsf(projection[5]);
        ReleaseSRWLockExclusive(&gSnowViewLock);
    }

    void ShowIncheonTitle() { gTitleAt.store(GetTickCount64()); }

    void RequestIncheonSceneFrame(const char* path)
    {
        if (DebugCaptureAllowed()) gQuayFrame.store(path);
    }

    void RequestIncheonDelayedFrame(const char* path, unsigned delayMs)
    {
        if (!DebugCaptureAllowed()) return;
        gDelayedFrameAt.store(GetTickCount64() + delayMs);
        gDelayedFrame.store(path);
    }

    void SetIncheonWeather(bool capture)
    {
        const bool allow = capture && DebugCaptureAllowed();
        gCapture.store(allow);
        gCaptureEnabled.store(allow);
        gWeather.store(true);
    }

    void ClearIncheonWeather()
    {
        gWeather.store(false);
        gCapture.store(false);
        gCaptureEnabled.store(false);
        gQuayFrame.store(nullptr);
        gTitleAt.store(0);
    }

    bool IncheonWeatherEnabled() { return gWeather.load(); }
    bool IncheonCapturePending() { return gQuayFrame.load() != nullptr; }
    bool IncheonCaptureEnabled() { return gCaptureEnabled.load(); }

    // 3D world-space snowfall particles + brief Hangul region watermark (all UI menus,
    // loading screen, world map, blips, and subtitles use Sleeping Dogs' native UI systems).
    static constexpr char kSnowShader[] = R"(
cbuffer View : register(b0) {
    float elapsed; float aspect; float2 padding;
    float4 cameraRight; float4 cameraUp; float4 cameraBack; float4 cameraOrigin;
    float4 lens;
};
struct Flake { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; float alpha : TEXCOORD1; };
float noise(float seed) { return frac(sin(seed * 17.917) * 3123.714); }
Flake vs(uint vertex : SV_VertexID, uint flake : SV_InstanceID) {
    const float2 corners[4] = { float2(-1,-1), float2(1,-1), float2(-1,1), float2(1,1) };
    float seed = flake + 1;
    float variation = noise(seed + 72);
    const float3 volume = float3(36, 36, 16);
    float3 phase = float3(noise(seed), noise(seed + 31), noise(seed + 27));
    float3 velocity = float3(.48, .24, -lerp(.72, 1.6, variation));
    float3 relative = (frac(phase + (elapsed * velocity - cameraOrigin.xyz) / volume + .5) - .5) * volume;
    relative.xy += float2(sin(elapsed * .9 + seed), cos(elapsed * .68 + seed)) * .2;
    float depth = -dot(relative, cameraBack.xyz);
    float2 xy = float2(dot(relative, cameraRight.xyz), dot(relative, cameraUp.xyz));
    float size = lerp(.006, .023, variation * variation);
    Flake o;
    o.uv = corners[vertex];
    o.alpha = lerp(.22, .76, variation) * smoothstep(.65, 1.5, depth) * (1 - smoothstep(13, 19, depth));
    float w = max(depth, .1);
    o.pos = depth > .5 ? float4((xy + o.uv * size) * lens.xy, .996 * w, w) : float4(4,4,0,1);
    return o;
}
float4 ps(Flake f) : SV_TARGET {
    return float4(.88, .93, 1, f.alpha * saturate((1 - length(f.uv)) * 2.6));
}

cbuffer RegionTitle : register(b1) { float2 extent; float opacity; float top; float2 center; float2 extra; };
Texture2D titleMask : register(t0);
SamplerState titleFilter : register(s0);
struct TitlePixel { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
TitlePixel titleVs(uint vertex : SV_VertexID) {
    const float2 corners[4] = { float2(0,0), float2(1,0), float2(0,1), float2(1,1) };
    TitlePixel o;
    o.uv = corners[vertex];
    o.pos = float4(float2(center.x + (o.uv.x - .5) * extent.x, top - o.uv.y * extent.y), 0, 1);
    return o;
}
float4 titlePs(TitlePixel p) : SV_TARGET {
    float ink = titleMask.Sample(titleFilter, p.uv).r;
    float shadow = titleMask.Sample(titleFilter, p.uv - float2(.004, .018)).r;
    float strength = saturate(ink + shadow * .52);
    float3 tint = float3(.91, .81, .61);
    return float4(tint * ink / max(strength, .01), strength * opacity);
}
)";

    static constexpr UINT kTitleWidth = 384, kTitleHeight = 126;

    static std::vector<uint8_t> TextInk(UINT width, UINT height)
    {
        BITMAPINFO bitmap{};
        bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth = width;
        bitmap.bmiHeader.biHeight = -static_cast<LONG>(height);
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        bitmap.bmiHeader.biCompression = BI_RGB;
        HDC dc = CreateCompatibleDC(nullptr);
        if (!dc) return {};
        void* pixels = nullptr;
        HBITMAP mask = CreateDIBSection(dc, &bitmap, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!mask) { DeleteDC(dc); return {}; }
        const auto oldMask = SelectObject(dc, mask);
        PatBlt(dc, 0, 0, width, height, BLACKNESS);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        const auto write = [&](const wchar_t* text, const wchar_t* family, int size, LONG top, LONG bottom) {
            HFONT font = CreateFontW(-size, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, family);
            if (!font) return;
            const auto oldFont = SelectObject(dc, font);
            RECT area{ 0, top, static_cast<LONG>(width), bottom };
            DrawTextW(dc, text, -1, &area, DT_CENTER | DT_NOPREFIX | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, oldFont);
            DeleteObject(font);
        };
        write(L"\uc778\ucc9c", L"Malgun Gothic", 47, 0, 62);
        write(L"15 SEPTEMBER 1950", L"Bahnschrift", 20, 66, 95);
        GdiFlush();
        const auto* rgba = static_cast<const uint8_t*>(pixels);
        std::vector<uint8_t> ink(width * height);
        for (size_t i = 0; i < ink.size(); ++i) ink[i] = rgba[i * 4 + 1];
        SelectObject(dc, oldMask);
        DeleteObject(mask);
        DeleteDC(dc);
        return ink;
    }

    struct TitlePlacementCB
    {
        float extent[2];
        float opacity;
        float top;
        float center[2];
        float extra[2];
    };
    static_assert(sizeof(TitlePlacementCB) == 32);

    struct SnowRenderer
    {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext1> context;
        ComPtr<ID3DDeviceContextState> state;
        ComPtr<ID3D11VertexShader> vertex;
        ComPtr<ID3D11PixelShader> pixel;
        ComPtr<ID3D11BlendState> blend;
        ComPtr<ID3D11Buffer> view;
        ComPtr<ID3D11Buffer> snowView;
        ComPtr<ID3D11RasterizerState> raster;
        ComPtr<ID3D11VertexShader> titleVertex;
        ComPtr<ID3D11PixelShader> titlePixel;
        ComPtr<ID3D11ShaderResourceView> titleTexture;
        ComPtr<ID3D11SamplerState> titleFilter;

        bool InitTitle(decltype(&D3DCompile) compile)
        {
            const auto ink = TextInk(kTitleWidth, kTitleHeight);
            if (ink.empty()) return false;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = kTitleWidth;
            desc.Height = kTitleHeight;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R8_UNORM;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{ ink.data(), kTitleWidth, 0 };
            ComPtr<ID3D11Texture2D> texture;
            if (FAILED(device->CreateTexture2D(&desc, &data, &texture)) ||
                FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &titleTexture))) return false;
            ComPtr<ID3DBlob> vs, ps;
            if (FAILED(compile(kSnowShader, sizeof(kSnowShader) - 1, "incheon", nullptr, nullptr, "titleVs", "vs_4_0", 0, 0, &vs, nullptr)) ||
                FAILED(compile(kSnowShader, sizeof(kSnowShader) - 1, "incheon", nullptr, nullptr, "titlePs", "ps_4_0", 0, 0, &ps, nullptr))) return false;
            D3D11_SAMPLER_DESC sampler{};
            sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sampler.MaxLOD = D3D11_FLOAT32_MAX;
            return SUCCEEDED(device->CreateSamplerState(&sampler, &titleFilter)) &&
                SUCCEEDED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &titleVertex)) &&
                SUCCEEDED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &titlePixel));
        }

        bool Init(ID3D11Device* base)
        {
            device = base;
            ComPtr<ID3D11Device1> d3d;
            if (FAILED(device.As(&d3d))) return false;
            ComPtr<ID3D11DeviceContext> immediate;
            d3d->GetImmediateContext(&immediate);
            if (FAILED(immediate.As(&context))) return false;
            const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
            if (FAILED(d3d->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION,
                __uuidof(ID3D11Device), nullptr, &state))) return false;
            static HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
            const auto compile = compiler ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
            if (!compile) return false;
            Log("incheon: region title renderer %s", InitTitle(compile) ? "ready" : "unavailable");
            ComPtr<ID3DBlob> vs, ps;
            if (FAILED(compile(kSnowShader, sizeof(kSnowShader) - 1, "snow", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vs, nullptr)) ||
                FAILED(compile(kSnowShader, sizeof(kSnowShader) - 1, "snow", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &ps, nullptr))) return false;
            if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex)) ||
                FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel))) return false;
            D3D11_BLEND_DESC bd{};
            auto& rt = bd.RenderTarget[0];
            rt.BlendEnable = TRUE;
            rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
            rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
            rt.BlendOp = D3D11_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D11_BLEND_ONE;
            rt.DestBlendAlpha = D3D11_BLEND_ZERO;
            rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
            D3D11_BUFFER_DESC cb{};
            cb.ByteWidth = sizeof(TitlePlacementCB);
            cb.Usage = D3D11_USAGE_DEFAULT;
            cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            D3D11_RASTERIZER_DESC rs{};
            rs.FillMode = D3D11_FILL_SOLID;
            rs.CullMode = D3D11_CULL_NONE;
            rs.DepthClipEnable = TRUE;
            const bool ready = SUCCEEDED(device->CreateBlendState(&bd, &blend)) &&
                SUCCEEDED(device->CreateBuffer(&cb, nullptr, &view)) && SUCCEEDED(device->CreateRasterizerState(&rs, &raster));
            cb.ByteWidth = 96;
            return ready && SUCCEEDED(device->CreateBuffer(&cb, nullptr, &snowView));
        }

        bool Draw(ID3D11Texture2D* back, const D3D11_TEXTURE2D_DESC& desc)
        {
            // Never draw over Sleeping Dogs' native Loading, World Map, or Pause Menu screens!
            if (IncheonWorldMapOpen() || IncheonPauseMenuOpen() || IncheonArrivalLoading()) return true;

            ComPtr<ID3D11RenderTargetView> target;
            if (FAILED(device->CreateRenderTargetView(back, nullptr, &target))) return false;
            static const auto started = GetTickCount64();
            const auto now = GetTickCount64();
            const float timeSec = static_cast<float>(now - started) / 1000.f;
            const float aspect = static_cast<float>(desc.Height) / desc.Width;
            float data[24] = { timeSec, aspect, 0, 0 };
            AcquireSRWLockShared(&gSnowViewLock);
            std::memcpy(data + 4, gSnowCamera, sizeof(gSnowCamera));
            ReleaseSRWLockShared(&gSnowViewLock);
            const D3D11_VIEWPORT viewport{ 0, 0, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0, 1 };
            ComPtr<ID3DDeviceContextState> saved;
            context->SwapDeviceContextState(state.Get(), &saved);
            context->UpdateSubresource(snowView.Get(), 0, nullptr, data, 0, 0);
            context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
            context->OMSetBlendState(blend.Get(), nullptr, 0xffffffff);
            context->RSSetState(raster.Get());
            context->RSSetViewports(1, &viewport);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

            // 3D winter snowfall particles
            context->VSSetShader(vertex.Get(), nullptr, 0);
            context->VSSetConstantBuffers(0, 1, snowView.GetAddressOf());
            context->PSSetShader(pixel.Get(), nullptr, 0);
            if (data[20] > .1f && data[21] > .1f) context->DrawInstanced(4, 2048, 0, 0);

            // Brief Hangul region arrival watermark (fades out after 6s)
            const auto titleAt = gTitleAt.load();
            if (titleAt && titleVertex && titlePixel && titleTexture && titleFilter) {
                const float age = static_cast<float>(now - titleAt) / 1000.f;
                if (age < 6.f) {
                    const float extX = .25f * (static_cast<float>(kTitleWidth) / kTitleHeight) * aspect;
                    const float opacity = (std::min)(1.f, (6.f - age) / 1.2f);
                    const float top = IncheonIntroActive() ? .78f : .93f;
                    const TitlePlacementCB cb{ {extX, .25f}, opacity, top, {0.f, 0.f}, {0.f, 0.f} };
                    context->UpdateSubresource(view.Get(), 0, nullptr, &cb, 0, 0);
                    context->VSSetConstantBuffers(1, 1, view.GetAddressOf());
                    context->PSSetConstantBuffers(1, 1, view.GetAddressOf());
                    context->VSSetShader(titleVertex.Get(), nullptr, 0);
                    context->PSSetShader(titlePixel.Get(), nullptr, 0);
                    context->PSSetShaderResources(0, 1, titleTexture.GetAddressOf());
                    context->PSSetSamplers(0, 1, titleFilter.GetAddressOf());
                    context->Draw(4, 0);
                }
            }

            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->SwapDeviceContextState(saved.Get(), nullptr);
            return true;
        }
    };

    static bool Capture(ID3D11Device* device, ID3D11Texture2D* back, D3D11_TEXTURE2D_DESC desc, const char* path)
    {
        const bool rgba = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        if ((!rgba && !bgra) || desc.SampleDesc.Count != 1) return false;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = desc.MiscFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
        ComPtr<ID3D11DeviceContext> ctx;
        device->GetImmediateContext(&ctx);
        ctx->CopyResource(staging.Get(), back);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        const UINT pitch = (desc.Width * 3 + 3) & ~3u;
        const BITMAPFILEHEADER fileHeader{ 0x4D42, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + pitch * desc.Height,
            0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) };
        const BITMAPINFOHEADER header{ sizeof(BITMAPINFOHEADER), LONG(desc.Width), -LONG(desc.Height), 1, 24,
            BI_RGB, pitch * desc.Height, 0, 0, 0, 0 };
        bool ok = false;
        if (FILE* file = fopen(path, "wb")) {
            std::vector<uint8_t> line(pitch);
            fwrite(&fileHeader, sizeof(fileHeader), 1, file);
            fwrite(&header, sizeof(header), 1, file);
            for (UINT y = 0; y < desc.Height; ++y) {
                const auto* src = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
                for (UINT x = 0; x < desc.Width; ++x) {
                    line[x * 3] = src[x * 4 + (rgba ? 2 : 0)];
                    line[x * 3 + 1] = src[x * 4 + 1];
                    line[x * 3 + 2] = src[x * 4 + (rgba ? 0 : 2)];
                }
                fwrite(line.data(), 1, pitch, file);
            }
            ok = !ferror(file);
            if (fclose(file)) ok = false;
        }
        ctx->Unmap(staging.Get(), 0);
        return ok;
    }

    void DrawIncheonWeather(IDXGISwapChain* chain)
    {
        ComPtr<ID3D11Texture2D> back;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
        ComPtr<ID3D11Device> device;
        back->GetDevice(&device);
        static SnowRenderer snow;
        static bool ready;
        if (IncheonWeatherEnabled() && snow.device.Get() != device.Get()) {
            snow = {};
            ready = snow.Init(device.Get());
            Log("incheon: winter snowfall renderer %s", ready ? "ready" : "unavailable");
        }
        D3D11_TEXTURE2D_DESC desc{};
        back->GetDesc(&desc);
        if (desc.Width && desc.Height) {
            gBackBufferW.store(static_cast<float>(desc.Width), std::memory_order_relaxed);
            gBackBufferH.store(static_cast<float>(desc.Height), std::memory_order_relaxed);
        }
        if (ready && IncheonWeatherEnabled()) snow.Draw(back.Get(), desc);
        if (DebugCaptureAllowed()) {
            if (const char* path = gQuayFrame.exchange(nullptr))
                Log("incheon: quay preview %s (%s)", Capture(device.Get(), back.Get(), desc, path) ? "saved" : "failed", path);
            if (gDelayedFrame.load() && GetTickCount64() >= gDelayedFrameAt.load()) {
                if (const char* path = gDelayedFrame.exchange(nullptr))
                    Log("incheon: delayed preview %s (%s)", Capture(device.Get(), back.Get(), desc, path) ? "saved" : "failed", path);
            }
            static const ULONGLONG first = GetTickCount64();
            if (GetTickCount64() - first > 2200 && gCapture.exchange(false)) {
                Log("incheon: preview %s", Capture(device.Get(), back.Get(), desc, "sdmod\\incheon-preview.bmp") ? "saved" : "failed");
            }
        }
    }
}
