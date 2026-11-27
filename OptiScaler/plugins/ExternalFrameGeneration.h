#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

// The v6 report counts output presents and real frames over the same sample.
struct ExternalFrameGenerationActivity
{
    bool generating = false;
    double outputPerBase = 1.0;

    static ExternalFrameGenerationActivity FromReport(bool generating, float outputFps, float baseFps)
    {
        if (!generating)
            return {};

        if (outputFps <= 0.0f || baseFps <= 0.0f || !std::isfinite(outputFps) || !std::isfinite(baseFps))
            return { true, 2.0 };

        const auto ratio = static_cast<double>(outputFps) / baseFps;
        return { true, std::clamp(ratio, 1.0, 16.0) };
    }

    uint32_t PresentsPerBase() const { return static_cast<uint32_t>(std::ceil(outputPerBase)); }

    uint32_t BaseIntervalUs(float outputFps) const
    {
        if (outputFps <= 0.0f || !std::isfinite(outputFps))
            return 0;
        const auto interval = std::round(1'000'000.0 * outputPerBase / outputFps);
        return static_cast<uint32_t>(std::min(interval, static_cast<double>((std::numeric_limits<uint32_t>::max)())));
    }
};

// Access is serialized with the plugin report. Once creation starts, a new owner cannot intercept that swap chain.
class ExternalFrameGenerationOwner
{
  public:
    enum class ClaimResult
    {
        Accepted,
        Busy,
        SwapChainStarted,
    };

    ClaimResult Claim(const void* plugin)
    {
        if (plugin == nullptr || _native || (_plugin != nullptr && _plugin != plugin))
            return ClaimResult::Busy;
        if (_plugin == nullptr && _swapChainStarted)
            return ClaimResult::SwapChainStarted;
        _plugin = plugin;
        return ClaimResult::Accepted;
    }

    bool Release(const void* plugin)
    {
        if (plugin == nullptr || _plugin != plugin)
            return false;
        _plugin = nullptr;
        return true;
    }

    bool ReserveNative()
    {
        if (HasPlugin())
            return false;
        _native = true;
        return true;
    }

    bool HasPlugin() const { return _plugin != nullptr; }
    void NoteSwapChainCreation() { _swapChainStarted = true; }

  private:
    const void* _plugin = nullptr;
    bool _native = false;
    bool _swapChainStarted = false;
};

inline bool IsExternalFrameGenerationFresh(uint64_t reportedAt, uint64_t now)
{
    return now - reportedAt <= 500;
}
