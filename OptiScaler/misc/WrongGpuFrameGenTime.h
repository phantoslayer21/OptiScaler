#pragma once

// WrongGPU edition, plugin interface 9: the "Frame Gen Time" readout of the FPS overlay and the menu. The FG owner
// (WrongGPU's frame generation) reports the GPU time its frame generation took per game frame
// (ReportFrameGenerationTime): every timed piece of its GPU work for one game frame, all generated images of that frame
// included, from GPU timestamps. No D3D and no OptiScaler state here, so wronggpu-edition-tests/frame_gen_time_test.cpp tests it alone.
//
// Shown:  hidden without an external FG owner (plain OptiScaler, or OptiScaler's own FG): nothing to report.
//         "n/a" while the owner does not generate, has not reported, its report is older than kFreshMs, or reported
//         0 / an invalid number (an older plugin that never calls the function, a WrongGPU build without the timer).
//         Never a made-up 0.00 ms.
// Avg:    the mean of the values shown since the readout last became available (a fixed ring, no allocation); it
//         starts over every time the readout goes to "n/a", so an old session never mixes in.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace WrongGpuFrameGenTime
{

// A report counts for this long (the plugin reports a few times per second).
constexpr uint64_t kFreshMs = 500;
// Above this the value is not a frame's GPU time (a broken timer or a stall): shown as "n/a".
constexpr float kMaxPlausibleMs = 1000.0f;

struct Report
{
    float gpuMs = 0.0f;
    uint32_t generatedImages = 0;
    uint64_t at = 0; // tick of the report, 0: none yet

    static Report Make(float gpuMs, uint32_t generatedImages, uint64_t nowMs)
    {
        Report r;
        r.gpuMs = std::isfinite(gpuMs) && gpuMs > 0.0f && gpuMs <= kMaxPlausibleMs ? gpuMs : 0.0f;
        r.generatedImages = generatedImages;
        r.at = nowMs == 0 ? 1 : nowMs;
        return r;
    }
};

enum class State
{
    Hidden,      // no external FG owner: the row and the menu line are not drawn
    NotAvailable, // "n/a"
    Available,   // gpuMs is a measured value
};

struct Shown
{
    State state = State::Hidden;
    float gpuMs = 0.0f;
    uint32_t generatedImages = 0;
};

inline Shown Evaluate(bool externalOwner, bool generating, const Report& report, uint64_t nowMs)
{
    if (!externalOwner)
        return {};

    const bool fresh = report.at != 0 && nowMs >= report.at && nowMs - report.at <= kFreshMs;
    if (!generating || !fresh || !(report.gpuMs > 0.0f))
        return { State::NotAvailable, 0.0f, 0 };

    return { State::Available, report.gpuMs, report.generatedImages };
}

// The average shown next to the value. Push once per overlay frame while Available, Reset otherwise.
class Average
{
  public:
    static constexpr int kSize = 256;

    void Push(float ms)
    {
        if (!(ms > 0.0f) || !std::isfinite(ms))
            return;
        if (_count == kSize)
            _sum -= _values[_next];
        else
            _count++;
        _values[_next] = ms;
        _sum += ms;
        _next = (_next + 1) % kSize;
    }

    void Reset() { *this = Average(); }

    bool Empty() const { return _count == 0; }
    double Value() const { return _count ? _sum / _count : 0.0; }

  private:
    float _values[kSize] = {};
    double _sum = 0.0;
    int _count = 0;
    int _next = 0;
};

// The value as the overlay and the menu print it: "3.21 ms" or "n/a".
inline std::string ValueText(const Shown& shown)
{
    if (shown.state != State::Available)
        return "n/a";
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f ms", shown.gpuMs);
    return buffer;
}

// The average as printed, empty when it is not shown ("n/a", or nothing averaged yet).
inline std::string AverageText(const Shown& shown, const Average& average)
{
    if (shown.state != State::Available || average.Empty())
        return {};
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f ms", average.Value());
    return buffer;
}

// The menu footer's line, the same words as its upscaler line.
inline std::string MenuLine(const Shown& shown, const Average& average)
{
    if (shown.state == State::Hidden)
        return {};
    if (shown.state != State::Available)
        return "Frame gen GPU time: n/a";
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "Frame gen GPU time: %.2fms (avg: %.2fms)", shown.gpuMs,
                  average.Empty() ? static_cast<double>(shown.gpuMs) : average.Value());
    return buffer;
}

} // namespace WrongGpuFrameGenTime
