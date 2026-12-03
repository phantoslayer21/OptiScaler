#pragma once

// WrongGPU edition: what the FPS overlay and the menu read out while an external FG plugin (WrongGPU) owns the FG
// output. No D3D and no OptiScaler state here, so wronggpu-edition-tests/overlay_readout_test.cpp tests it on its own.
//
// 1. Upscaler time. The upscaler's GPU timer is started and stopped on the game's thread (Evaluate). Without external
//    FG the host's Present reads it on the game's thread too. An external FG plugin presents on its own thread
//    (Compatible / DXGI: every real and generated image goes through the host's Present there) or never through the
//    host's Present (Precise / HWFQ), so its Present must not touch the timer (edition item 8). The timer is then read
//    in Evaluate, on the game's thread, before this frame's timer starts. Exactly one of the two reads.
// 2. Frame time. The overlay's frame time, its average and the graph are what reaches the screen (real and generated
//    images), as with OptiScaler's own FG and with Compatible. With Precise the plugin runs the overlay frame once per
//    game frame (RenderOverlayLayer), so the measured interval is the game's frame time; it is scaled by the reported
//    base / shown rates. The FPS row keeps "shown/game".
// 3. API name. The menu's header names the game's API from the upscaler the game created; with only the plugin's ray
//    reconstruction no OptiScaler upscaler is created, so it falls back to the swap chain's API (as the FPS overlay).

#include <cmath>

namespace WrongGpuReadout
{

// 1. Who reads the upscaler GPU timer this frame.
inline bool UpscalerTimeReadAtPresent(bool externalFgOwner, bool willPresent, bool optiFgRunning)
{
    return !externalFgOwner && willPresent && !optiFgRunning;
}

inline bool UpscalerTimeReadAtEvaluate(bool externalFgOwner, bool haveGameQueue)
{
    return externalFgOwner && haveGameQueue;
}

// 2. The frame time the overlay shows, from the measured interval between two overlay frames.
// layerFrame: this overlay frame is drawn into a plugin's layer (once per game frame).
inline double ShownFrameTimeMs(double measuredMs, bool layerFrame, bool generating, float shownFps, float baseFps)
{
    if (!layerFrame || !generating || !(shownFps > 0.0f) || !std::isfinite(shownFps))
        return measuredMs;

    // The game's frame time over the images shown per game frame: game hitches stay visible in the graph
    if (baseFps > 0.0f && std::isfinite(baseFps) && baseFps <= shownFps && measuredMs > 0.0 &&
        std::isfinite(measuredMs))
        return measuredMs * static_cast<double>(baseFps) / static_cast<double>(shownFps);

    return 1000.0 / static_cast<double>(shownFps);
}

// 3. The API the menu's header names.
template <typename Api> Api HeaderApi(Api upscalerApi, Api swapchainApi, Api notSelected)
{
    return upscalerApi != notSelected ? upscalerApi : swapchainApi;
}

} // namespace WrongGpuReadout
