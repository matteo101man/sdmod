#include "modmenu.hh"
#include "log.hh"
#include <windows.h>
#include <gdiplus.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace sdmod
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        SRWLOCK gPreviewLock = SRWLOCK_INIT;
        std::string gPreview;

        struct PreviewTexture
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11Texture2D> texture;
            std::string path;
            UINT width{}, height{};
            DXGI_FORMAT format{};

            void Load(ID3D11Device* gpu, const std::string& file, UINT w, UINT h, DXGI_FORMAT fmt)
            {
                if (gpu == device.Get() && file == path && width == w && height == h && fmt == format) return;
                texture.Reset();
                device = gpu;
                path = file;
                width = w;
                height = h;
                format = fmt;

                static const auto gdiplus = [] {
                    ULONG_PTR token{};
                    Gdiplus::GdiplusStartupInput input;
                    return Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok ? token : 0;
                }();
                if (!gdiplus) return;
                wchar_t wide[MAX_PATH]{};
                if (!MultiByteToWideChar(CP_ACP, 0, file.c_str(), -1, wide, MAX_PATH)) return;
                Gdiplus::Bitmap source(wide);
                if (source.GetLastStatus() != Gdiplus::Ok || !source.GetWidth() || !source.GetHeight() ||
                    source.GetWidth() > 4096 || source.GetHeight() > 4096) return;
                Gdiplus::Bitmap resized(w, h, PixelFormat32bppARGB);
                {
                    Gdiplus::Graphics graphics(&resized);
                    graphics.Clear(Gdiplus::Color(255, 18, 24, 30));
                    graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                    const double factor = (std::min)(double(w) / source.GetWidth(), double(h) / source.GetHeight());
                    const INT x = static_cast<INT>(source.GetWidth() * factor);
                    const INT y = static_cast<INT>(source.GetHeight() * factor);
                    graphics.DrawImage(&source, (static_cast<INT>(w) - x) / 2, (static_cast<INT>(h) - y) / 2, x, y);
                    graphics.Flush(Gdiplus::FlushIntentionSync);
                }
                Gdiplus::BitmapData pixels{};
                Gdiplus::Rect area(0, 0, w, h);
                if (resized.LockBits(&area, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &pixels) != Gdiplus::Ok) return;
                std::vector<uint8_t> rgb(size_t(w) * h * 4);
                const bool rgba = fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
                for (UINT row = 0; row < h; ++row) {
                    const auto* src = static_cast<uint8_t*>(pixels.Scan0) + ptrdiff_t(row) * pixels.Stride;
                    auto* dst = rgb.data() + size_t(row) * w * 4;
                    for (UINT col = 0; col < w; ++col, src += 4, dst += 4) {
                        dst[0] = src[rgba ? 2 : 0];
                        dst[1] = src[1];
                        dst[2] = src[rgba ? 0 : 2];
                        dst[3] = 255;
                    }
                }
                resized.UnlockBits(&pixels);
                D3D11_TEXTURE2D_DESC desc{};
                desc.Width = w; desc.Height = h;
                desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
                desc.Format = fmt; desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SUBRESOURCE_DATA data{rgb.data(), w * 4, 0};
                if (SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)))
                    Log("mod manager: thumbnail drawn from %s", path.c_str());
            }
        };
    }

    void SetModMenuThumbnail(const std::string& path)
    {
        AcquireSRWLockExclusive(&gPreviewLock);
        if (gPreview != path && !path.empty()) Log("mod manager: thumbnail selected %s", path.c_str());
        gPreview = path;
        ReleaseSRWLockExclusive(&gPreviewLock);
    }

    void DrawModMenuThumbnail(IDXGISwapChain* chain)
    {
        AcquireSRWLockShared(&gPreviewLock);
        const auto file = gPreview;
        ReleaseSRWLockShared(&gPreviewLock);
        if (file.empty()) return;
        ComPtr<ID3D11Texture2D> back;
        ComPtr<ID3D11Device> device;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&back))) ||
            FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))) return;
        D3D11_TEXTURE2D_DESC desc{};
        back->GetDesc(&desc);
        if (desc.SampleDesc.Count != 1 || desc.Width < 640 ||
            (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
             desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return;
        const UINT x = desc.Width * 69 / 100, y = desc.Height * 22 / 100;
        const UINT w = (std::min)(desc.Width / 4, desc.Height * 43 / 100), h = w * 9 / 16;
        static PreviewTexture preview;
        preview.Load(device.Get(), file, w, h, desc.Format);
        if (!preview.texture) return;
        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        context->CopySubresourceRegion(back.Get(), 0, x, y, 0, preview.texture.Get(), 0, nullptr);
    }
}
