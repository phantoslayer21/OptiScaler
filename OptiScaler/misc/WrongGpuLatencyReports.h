#pragma once

// WrongGPU edition: which low latency input fills the frame reports behind the FPS overlay's "Low latency timings" row,
// how a marker goes into its report, which report the row shows, and when the Auto input takes AntiLag 2 for the frame
// generation it reports (WRONGGPU-EDITION.md item 11). Kept free of OptiScaler's state so
// wronggpu-edition-tests/latency_reports_test.cpp can test it. Inputs are LowLatencyInput values as numbers, 0 is None.
// Reports are FrameReport (low_latency/ll_util.h) or anything with its field names.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace wronggpu_edition
{

// LowLatencyInput and MarkerType values this needs (input_common.cpp checks them against the enums)
constexpr uint32_t kInputAntiLag2 = 2, kInputReflex = 3, kInputXeLL = 4, kInputUeLowLatency = 5, kInputOptiScaler = 6;
constexpr size_t kSimulationStart = 0, kSimulationEnd = 1, kRenderSubmitStart = 2, kRenderSubmitEnd = 3,
                 kPresentStart = 4, kPresentEnd = 5, kInputSample = 6;

// The inputs with frame ids, in the Auto input's order
constexpr uint32_t kInputsWithFrameIds[] = { kInputReflex, kInputXeLL, kInputUeLowLatency, kInputOptiScaler };

// Whether something last seen at present `last` (stored as present count + 1, 0 = never) is within `window` presents
// of `presentCount`. Another thread can store a newer present than the count this one loaded, that one is recent too.
inline bool WithinPresents(uint64_t last, uint64_t presentCount, uint64_t window)
{
    if (last == 0)
        return false;

    if (last > presentCount + 1)
        return true;

    return presentCount + 1 - last < window;
}

// The input whose markers fill the reports. noFrameIds: the active input has no frame ids (AntiLag 2) and no other
// input sends them, nothing fills the reports and the row says the timings aren't measured.
struct LatencyReportSource
{
    uint32_t input = 0;
    bool noFrameIds = false;

    bool operator==(const LatencyReportSource& other) const
    {
        return input == other.input && noFrameIds == other.noFrameIds;
    }
    bool operator!=(const LatencyReportSource& other) const { return !(*this == other); }
};

// One low latency marker as InputCommon::set_marker sees it
struct LatencyMarker
{
    uint32_t input = 0;
    bool active = false;        // From the active input
    bool localContext = false;  // From a context OptiScaler made
    bool noFrameId = false;     // The input has no frame ids (AntiLag 2)
    bool typeSupported = false; // The input's marker mode has this type
    size_t type = 0;            // MarkerType
    uint64_t frameId = 0;
};

// What the marker does: clear the reports first (a new source, or the source's frame ids started over), then report
// it under frameId
struct LatencyReportStep
{
    bool clearReports = false;
    bool report = false;
    uint64_t frameId = 0;
    LatencyReportSource source {};
};

// The Auto input takes AntiLag 2 when the game reports its frame generation through it (the game's FSR-FG). Not while
// a plugin's frame generation (WrongGPU's) generates or just did (ExternalFrameGenerationHold): then the frames on
// screen are the plugin's, the game's frame generation doesn't present, and the output's AntiLag 2 pacing is paused
// anyway. Taking AntiLag 2 there would only drop the game's Reflex markers, the ones with frame ids.
inline bool AutoTakesFrameGenerationAntiLag2(bool antiLag2Available, bool antiLag2ReportsFrameGeneration,
                                             bool externalFrameGenerationHolds)
{
    return antiLag2Available && antiLag2ReportsFrameGeneration && !externalFrameGenerationHolds;
}

// A plugin's frame generation report can drop for a moment (a real-only interval, a late report). The Auto input only
// goes back to AntiLag 2 once it stayed off for SteadyPresents presents, so it doesn't flap between inputs.
class ExternalFrameGenerationHold
{
  public:
    static constexpr uint64_t SteadyPresents = 120;

    void Update(bool generating, uint64_t presentCount)
    {
        if (generating)
            _lastGenerating = presentCount + 1;
    }

    bool Holds(uint64_t presentCount) const
    {
        return WithinPresents(_lastGenerating.load(), presentCount, SteadyPresents);
    }

  private:
    std::atomic_uint64_t _lastGenerating { 0 };
};

// A report shows a frame once two of the game's markers are in it (simulation start to present end, in microseconds,
// 0 = not sent). The driver, OS queue and GPU times are filled in with every marker, they don't count.
inline bool ReportHasFrame(uint64_t simStart, uint64_t simEnd, uint64_t renderSubmitStart, uint64_t renderSubmitEnd,
                           uint64_t presentStart, uint64_t presentEnd)
{
    const uint64_t times[] = { simStart, simEnd, renderSubmitStart, renderSubmitEnd, presentStart, presentEnd };
    int markers = 0;

    for (auto time : times)
    {
        if (time != 0)
            markers++;
    }

    return markers >= 2;
}

// The simulation start times add_marker_to_report keeps for gpuFrameTimeUs
struct ReportClock
{
    bool started = false;
    uint64_t lastSimStart = 0;
    uint64_t secondLastSimStart = 0;
};

// A marker into its frame's report (InputCommon::add_marker_to_report), nowUs is the time it came. The report of an
// older frame id in that slot starts over. The driver, OS queue and GPU times stand in for what only the driver knows.
template <typename Report>
void ApplyMarker(Report& report, uint64_t frameId, size_t type, uint64_t nowUs, ReportClock& clock)
{
    if (!clock.started)
        clock = { true, nowUs, nowUs };

    if (report.frameID != frameId)
        report = Report {};

    report.frameID = frameId;
    report.gpuFrameTimeUs = static_cast<uint32_t>(clock.lastSimStart - clock.secondLastSimStart);
    report.gpuActiveRenderTimeUs = 100;
    report.driverStartTime = nowUs;
    report.driverEndTime = nowUs + 100;
    report.gpuRenderStartTime = nowUs;
    report.gpuRenderEndTime = nowUs + 100;
    report.osRenderQueueStartTime = nowUs;
    report.osRenderQueueEndTime = nowUs + 100;

    switch (type)
    {
    case kSimulationStart:
        clock.secondLastSimStart = clock.lastSimStart;
        clock.lastSimStart = nowUs;
        report.simStartTime = nowUs;
        break;
    case kSimulationEnd:
        report.simEndTime = nowUs;
        break;
    case kRenderSubmitStart:
        report.renderSubmitStartTime = nowUs;
        break;
    case kRenderSubmitEnd:
        report.renderSubmitEndTime = nowUs;
        break;
    case kPresentStart:
        report.presentStartTime = nowUs;
        break;
    case kPresentEnd:
        report.presentEndTime = nowUs;
        break;
    case kInputSample:
        report.inputSampleTime = nowUs;
        break;
    default:
        break;
    }
}

// The report the row shows (InputCommon::get_timing_data): the one `complete` frames on from the newest one's slot,
// which wraps to the newest complete one. Its range runs from its first to its last time.
struct ReportRange
{
    size_t index = 0;
    uint64_t start = 0;
    uint64_t end = 0;
};

template <typename Report, size_t N>
bool LatestReportRange(const Report (&reports)[N], size_t complete, ReportRange& out)
{
    size_t maxIdx = 0;

    for (size_t i = 1; i < N; i++)
    {
        if (reports[i].frameID > reports[maxIdx].frameID)
            maxIdx = i;
    }

    const auto index = (complete + maxIdx) % N;
    const auto& r = reports[index];
    const uint64_t times[] = { r.simStartTime,         r.simEndTime,        r.renderSubmitStartTime,
                               r.renderSubmitEndTime,  r.presentStartTime,  r.presentEndTime,
                               r.driverStartTime,      r.driverEndTime,     r.osRenderQueueStartTime,
                               r.osRenderQueueEndTime, r.gpuRenderStartTime };

    uint64_t start = UINT64_MAX;
    uint64_t end = 0;

    for (auto time : times)
    {
        if (time == 0)
            continue;

        if (time < start)
            start = time;

        if (time > end)
            end = time;
    }

    // No reports (an input without frame ids, or one that just changed) or just one marker
    if (end <= start || !ReportHasFrame(r.simStartTime, r.simEndTime, r.renderSubmitStartTime, r.renderSubmitEndTime,
                                        r.presentStartTime, r.presentEndTime))
    {
        return false;
    }

    out = { index, start, end };
    return true;
}

template <size_t InputCount> class LatencyReports
{
  public:
    // An input sends frame ids while its last marker with one is this many presents old or newer
    static constexpr uint64_t RecentPresents = 120;
    static constexpr size_t MarkerTypes = 6; // Simulation start to present end
    // Frame ids this far below the source's highest one are the game starting over (a load, a restart), not markers
    // out of order. The ring of reports holds 70.
    static constexpr uint64_t RestartGap = 70;

    void NoteMarker(uint32_t input, bool noFrameId, bool hasIds, uint64_t presentCount)
    {
        if (input >= InputCount)
            return;

        _noFrameIdInput[input] = noFrameId;

        if (hasIds)
            _lastIdPresent[input] = presentCount + 1;
    }

    bool SendsFrameIds(uint32_t input, uint64_t presentCount) const
    {
        return input < InputCount && WithinPresents(_lastIdPresent[input].load(), presentCount, RecentPresents);
    }

    // The active input when it sends frame ids. Otherwise the first input in preference order that does: the game's
    // Reflex markers keep coming next to AntiLag 2, also after the Auto input switched to it. Otherwise the active
    // input: one without frame ids fills nothing (noFrameIds), one with them that went quiet (Reflex in a menu) stays
    // the source and keeps its reports.
    template <size_t N>
    LatencyReportSource Choose(uint32_t active, const uint32_t (&preference)[N], uint64_t presentCount) const
    {
        if (active != 0 && SendsFrameIds(active, presentCount))
            return { active, false };

        for (auto input : preference)
        {
            if (input != active && SendsFrameIds(input, presentCount))
                return { input, false };
        }

        if (active != 0 && active < InputCount && _noFrameIdInput[active].load())
            return { active, true };

        return { active, false };
    }

    // True when the source differs from the one before. The reports start over then: frame ids of another source don't
    // continue the old ones, the newest old report would stay in the overlay. A switch of the active input that keeps
    // the source keeps the reports.
    bool SourceChanged(LatencyReportSource source)
    {
        const uint64_t packed = (static_cast<uint64_t>(source.input) << 1) | (source.noFrameIds ? 1u : 0u);

        if (_lastSource.load() == packed || _lastSource.exchange(packed) == packed)
            return false;

        Restart(0);
        return true;
    }

    // The source the last marker chose, none before the first
    LatencyReportSource Source() const
    {
        const auto packed = _lastSource.load();

        if (packed == ~0ull)
            return {};

        return { static_cast<uint32_t>(packed >> 1), (packed & 1) != 0 };
    }

    // Some games send a frame's marker twice (The Witcher 3 ends its render submit again after present), the first one
    // is the right one. The reports' own check, the output's (InputCommon::last_marker_frame_ids) only sees the active
    // input's markers.
    bool RepeatedMarker(size_t markerType, uint64_t frameId)
    {
        if (markerType >= MarkerTypes || frameId == 0)
            return false;

        return _lastReportedIds[markerType].exchange(frameId) == frameId;
    }

    // What one marker does to the reports. Called for every input's markers, the active input's once its type is
    // supported, another input's before the call returns UsingDifferentInput.
    LatencyReportStep Take(const LatencyMarker& marker, uint32_t activeInput, uint64_t presentCount)
    {
        LatencyReportStep step {};

        // OptiScaler's own contexts (FSR-FG's AntiLag 2, XeFG's XeLL) don't stand for the game's frames
        if (marker.localContext)
            return step;

        const bool hasIds = !marker.noFrameId && marker.frameId != 0;
        NoteMarker(marker.input, marker.noFrameId, hasIds, presentCount);

        step.source = Choose(activeInput, kInputsWithFrameIds, presentCount);
        step.clearReports = SourceChanged(step.source);

        // Without frame ids there's no frame to put a marker into. AntiLag 2's sleep and end of rendering calls can't
        // be paired: a pipelined game sleeps for the next frame before it ends rendering this one.
        if (step.source.input != marker.input || step.source.noFrameIds || !hasIds || !marker.typeSupported)
            return step;

        // The game's frame ids started over
        auto highest = _highestFrameId.load();

        if (marker.frameId + RestartGap < highest)
        {
            Restart(marker.frameId);
            step.clearReports = true;
        }
        else
        {
            while (marker.frameId > highest && !_highestFrameId.compare_exchange_weak(highest, marker.frameId))
            {
            }
        }

        if (RepeatedMarker(marker.type, marker.frameId))
            return step;

        step.report = true;
        step.frameId = marker.frameId;
        return step;
    }

  private:
    void Restart(uint64_t highest)
    {
        for (auto& id : _lastReportedIds)
            id = 0;

        _highestFrameId = highest;
    }

    std::array<std::atomic_uint64_t, InputCount> _lastIdPresent {};
    std::array<std::atomic_bool, InputCount> _noFrameIdInput {};
    std::array<std::atomic_uint64_t, MarkerTypes> _lastReportedIds {};
    std::atomic_uint64_t _lastSource { ~0ull }; // Nothing chosen yet
    std::atomic_uint64_t _highestFrameId { 0 };
};

} // namespace wronggpu_edition
