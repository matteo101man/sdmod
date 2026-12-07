#pragma once
#include <dxgi.h>

namespace sdmod
{
    void SetIncheonWeather(bool capture);
    void ClearIncheonWeather();
    void ShowIncheonTitle();
    void RequestIncheonSceneFrame(const char* path);
    void RequestIncheonDelayedFrame(const char* path, unsigned delayMs);
    bool IncheonWeatherEnabled();
    void SetIncheonArrivalLoading(bool active, bool freeRoam = false);
    bool IncheonArrivalLoading();
    bool IncheonCapturePending();
    bool IncheonCaptureEnabled();
    void SetIncheonSnowView(const float* cameraToWorld, const float* projection);
    void DrawIncheonWeather(IDXGISwapChain* chain);
    void IncheonBackBufferSize(float& width, float& height);
}
