#pragma once

// WrongGPU edition: which low latency input fills the frame reports behind the FPS overlay's "Low latency timings" row
// (WRONGGPU-EDITION.md item 11), and when the Auto input takes AntiLag 2 for the frame generation it reports. Kept free
// of OptiScaler's state so wronggpu-edition-tests/latency_reports_test.cpp can test it. Inputs are LowLatencyInput
// values as numbers, 0 is None.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace wronggpu_edition
{

// The input whose markers fill the reports. countedIds: that input has no frame ids (AntiLag 2), its markers are
// reported under ids OptiScaler counts from its simulation start markers.
struct LatencyReportSource
{
    uint32_t input = 0;
    bool countedIds = false;

    bool operator==(const LatencyReportSource& other) const
    {
        return input == other.input && countedIds == other.countedIds;
    }
    bool operator!=(const LatencyReportSource& other) const { return !(*this == other); }
};

// LowLatencyInput and MarkerType values this needs (input_common.cpp checks them against the enums)
constexpr uint32_t kInputAntiLag2 = 2, kInputReflex = 3, kInputXeLL = 4, kInputUeLowLatency = 5, kInputOptiScaler = 6;
constexpr size_t kSimulationStart = 0, kPresentStart = 4;

// The inputs with frame ids, in the Auto input's order
constexpr uint32_t kInputsWithFrameIds[] = { kInputReflex, kInputXeLL, kInputUeLowLatency, kInputOptiScaler };

// One low latency marker as InputCommon::set_marker sees it
struct LatencyMarker
{
    uint32_t input = 0;
    bool active = false;            // From the active input
    bool localContext = false;      // From a context OptiScaler made
    bool noFrameId = false;         // The input has no frame ids (AntiLag 2)
    bool typeSupported = false;     // The input's marker mode has this type
    bool sendsPresentStart = false; // The input's marker mode has present start (AntiLag 2 with frame generation)
    size_t type = 0;                // MarkerType
    uint64_t frameId = 0;
};

// What the marker does: clear the reports first (a new source), then report it under frameId
struct LatencyReportStep
{
    bool clearReports = false;
    bool report = false;
    uint64_t frameId = 0;
    LatencyReportSource source {};
};

// The Auto input takes AntiLag 2 when the game reports its frame generation through it (the game's FSR-FG). Not while
// a plugin's frame generation (WrongGPU's) generates: then the frames on screen are the plugin's, the game's frame
// generation doesn't present, and the output's AntiLag 2 pacing is paused anyway. Taking AntiLag 2 there would only
// drop the game's Reflex markers, the ones with frame ids.
inline bool AutoTakesFrameGenerationAntiLag2(bool antiLag2Available, bool antiLag2ReportsFrameGeneration,
                                             bool externalFrameGenerationGenerating)
{
    return antiLag2Available && antiLag2ReportsFrameGeneration && !externalFrameGenerationGenerating;
}

// A report shows a frame once two of the game's markers are in it (simulation start to present end, in microseconds,
// 0 = not sent). The driver, OS queue and GPU times are filled in with every marker, they don't count.
inline bool ReportHasFrame(uint64_t simStart, uint64_t simEnd, uint64_t renderSubmitStart, uint64_t renderSubmitEnd,
                           uint64_t presentStart, uint64_t presentEnd)
{
    int markers = 0;

    for (auto time : { simStart, simEnd, renderSubmitStart, renderSubmitEnd, presentStart, presentEnd })
    {
        if (time != 0)
            markers++;
    }

    return markers >= 2;
}

template <size_t InputCount> class LatencyReports
{
  public:
    // An input sends frame ids while its last marker with one is this many presents old or newer
    static constexpr uint64_t RecentPresents = 120;
    static constexpr size_t MarkerTypes = 6; // Simulation start to present end

    void NoteFrameIdMarker(uint32_t input, uint64_t presentCount)
    {
        if (input < InputCount)
            _lastIdPresent[input] = presentCount + 1;
    }

    bool SendsFrameIds(uint32_t input, uint64_t presentCount) const
    {
        if (input >= InputCount)
            return false;

        auto last = _lastIdPresent[input].load();
        return last != 0 && presentCount + 1 - last < RecentPresents;
    }

    // The active input when it sends frame ids. Without them (AntiLag 2, also after the Auto input switched to it) the
    // first input in preference order that does, the game's Reflex markers keep coming next to AntiLag 2. Only when
    // none does, the active input's own markers under counted ids.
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

        if (active != 0)
            return { active, true };

        return {};
    }

    // True when the source differs from the one before. The reports start over then: frame ids of another source don't
    // continue the old ones, the newest old report would stay in the overlay. A switch of the active input that keeps
    // the source keeps the reports.
    bool SourceChanged(LatencyReportSource source)
    {
        uint64_t packed = (static_cast<uint64_t>(source.input) << 1) | (source.countedIds ? 1u : 0u);

        if (_lastSource.exchange(packed) == packed)
            return false;

        for (auto& id : _lastReportedIds)
            id = 0;

        return true;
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

    // OptiScaler's frame id for a marker of an input without them: a new one with each simulation start, 0 before the
    // first
    uint64_t CountedId(bool simulationStart) { return simulationStart ? ++_counted : _counted.load(); }

    // What one marker does to the reports. Called for every input's markers, the active input's once its type is
    // supported, another input's before the call returns UsingDifferentInput.
    LatencyReportStep Take(const LatencyMarker& marker, uint32_t activeInput, uint64_t presentCount)
    {
        LatencyReportStep step {};

        // OptiScaler's own contexts (FSR-FG's AntiLag 2, XeFG's XeLL) don't stand for the game's frames
        if (marker.localContext)
            return step;

        const bool hasIds = !marker.noFrameId && marker.frameId != 0;

        if (hasIds)
            NoteFrameIdMarker(marker.input, presentCount);

        step.source = Choose(activeInput, kInputsWithFrameIds, presentCount);
        step.clearReports = SourceChanged(step.source);

        if (step.source.input != marker.input)
            return step;

        if (!step.source.countedIds)
        {
            if (!hasIds)
                return step;

            if (!marker.typeSupported || RepeatedMarker(marker.type, marker.frameId))
                return step;

            step.report = true;
            step.frameId = marker.frameId;
            return step;
        }

        // An input without frame ids (AntiLag 2) and nothing else that has them: its simulation start and present
        // start markers under ids counted from its simulation starts. Only once it sends present start markers
        // (AntiLag 2 with frame generation), reports of simulation starts alone would show a frame of 0.1 ms.
        if (!marker.active || !marker.noFrameId || !marker.sendsPresentStart)
            return step;

        if (marker.type != kSimulationStart && marker.type != kPresentStart)
            return step;

        step.frameId = CountedId(marker.type == kSimulationStart);
        step.report = step.frameId != 0;
        return step;
    }

  private:
    std::array<std::atomic_uint64_t, InputCount> _lastIdPresent {};
    std::array<std::atomic_uint64_t, MarkerTypes> _lastReportedIds {};
    std::atomic_uint64_t _lastSource { ~0ull }; // Nothing chosen yet
    std::atomic_uint64_t _counted { 0 };
};

} // namespace wronggpu_edition
