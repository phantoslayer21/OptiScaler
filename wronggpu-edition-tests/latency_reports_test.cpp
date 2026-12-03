// WrongGPU edition: tests of OptiScaler/misc/WrongGpuLatencyReports.h (which low latency input fills the reports behind
// the FPS overlay's "Low latency timings" row, and when the Auto input takes AntiLag 2). Built and run by
// .github/workflows/wronggpu-edition-tests.yml:  cl /EHsc /std:c++17 /I OptiScaler/misc latency_reports_test.cpp
//
// The overlay model below does what InputCommon::report_marker, add_marker_to_report and get_timing_data do with a
// step: clear the 70 reports on a new source, put the marker into the report of its frame id, and show the row when the
// report 64 frames after the newest one's slot (the oldest complete one) has a frame.

#include "WrongGpuLatencyReports.h"

#include <array>
#include <cstdio>

static int g_checks = 0, g_failures = 0;
#define CHECK(c)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        ++g_checks;                                                                                                    \
        if (!(c))                                                                                                      \
        {                                                                                                              \
            ++g_failures;                                                                                              \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);                                                           \
        }                                                                                                              \
    } while (0)

using namespace wronggpu_edition;

constexpr uint32_t kInputCount = 7; // LowLatencyInput::_
constexpr size_t kSimEnd = 1, kRenderSubmitStart = 2, kRenderSubmitEnd = 3, kPresentEnd = 5;

struct Report
{
    uint64_t frameId = 0;
    std::array<uint64_t, 6> times {}; // Simulation start to present end
    uint64_t driverStart = 0, driverEnd = 0;
};

struct Overlay
{
    LatencyReports<kInputCount> reports;
    std::array<Report, 70> ring {};
    uint64_t clock = 1000;
    int clears = 0;
    int reported = 0;

    LatencyReportStep Send(const LatencyMarker& marker, uint32_t active, uint64_t presents)
    {
        auto step = reports.Take(marker, active, presents);

        if (step.clearReports)
        {
            ring = {};
            clears++;
        }

        if (step.report)
        {
            auto& report = ring[step.frameId % ring.size()];

            if (report.frameId != step.frameId)
                report = Report {};

            clock += 500;
            report.frameId = step.frameId;
            report.driverStart = clock;
            report.driverEnd = clock + 100;

            if (marker.type < report.times.size())
                report.times[marker.type] = clock;

            reported++;
        }

        return step;
    }

    // get_timing_data's choice of report and its checks
    bool RowShown() const
    {
        size_t maxIdx = 0;
        for (size_t i = 1; i < ring.size(); i++)
        {
            if (ring[i].frameId > ring[maxIdx].frameId)
                maxIdx = i;
        }

        const auto& r = ring[(64 + maxIdx) % ring.size()];
        uint64_t start = UINT64_MAX, end = 0;

        for (auto t :
             { r.times[0], r.times[1], r.times[2], r.times[3], r.times[4], r.times[5], r.driverStart, r.driverEnd })
        {
            if (t == 0)
                continue;
            start = t < start ? t : start;
            end = t > end ? t : end;
        }

        return end > start && ReportHasFrame(r.times[0], r.times[1], r.times[2], r.times[3], r.times[4], r.times[5]);
    }
};

static LatencyMarker ReflexMarker(bool active, size_t type, uint64_t frameId)
{
    LatencyMarker m;
    m.input = kInputReflex;
    m.active = active;
    m.typeSupported = true;
    m.sendsPresentStart = true;
    m.type = type;
    m.frameId = frameId;
    return m;
}

// AntiLag 2: its sleep sends a simulation start with frame id 0; with frame generation (struct v2) also present start
// markers with its pseudo frame id
static LatencyMarker AntiLag2Marker(bool active, size_t type, bool frameGeneration, uint64_t pseudoId = 0)
{
    LatencyMarker m;
    m.input = kInputAntiLag2;
    m.active = active;
    m.noFrameId = true;
    m.sendsPresentStart = frameGeneration;
    m.typeSupported = type == kSimulationStart || (frameGeneration && type == kPresentStart);
    m.type = type;
    m.frameId = type == kPresentStart ? pseudoId : 0;
    return m;
}

static void ReflexFrame(Overlay& o, bool active, uint64_t frameId, uint64_t presents)
{
    for (size_t type : { kSimulationStart, kSimEnd, kRenderSubmitStart, kRenderSubmitEnd, kPresentStart, kPresentEnd })
        o.Send(ReflexMarker(active, type, frameId), active ? kInputReflex : kInputAntiLag2, presents);
}

static void TestAutoInput()
{
    // The game's FSR-FG reports its frames through AntiLag 2: Auto takes it, as upstream
    CHECK(AutoTakesFrameGenerationAntiLag2(true, true, false));
    // Not while WrongGPU's frame generation generates
    CHECK(!AutoTakesFrameGenerationAntiLag2(true, true, true));
    // Nothing to take otherwise
    CHECK(!AutoTakesFrameGenerationAntiLag2(true, false, false));
    CHECK(!AutoTakesFrameGenerationAntiLag2(false, true, false));
    CHECK(!AutoTakesFrameGenerationAntiLag2(true, false, true));
}

static void TestReportHasFrame()
{
    CHECK(!ReportHasFrame(0, 0, 0, 0, 0, 0));
    CHECK(!ReportHasFrame(5000, 0, 0, 0, 0, 0)); // A simulation start alone, the old 0.1 ms row
    CHECK(ReportHasFrame(5000, 0, 0, 0, 9000, 0));
    CHECK(ReportHasFrame(1, 2, 3, 4, 5, 6));
}

// Reflex active with FG off: the row shows, as in v9
static void TestReflexActive()
{
    Overlay o;
    for (uint64_t f = 1; f <= 80; f++)
        ReflexFrame(o, true, f, f);

    CHECK(o.RowShown());
    CHECK(o.clears == 1); // The first source only
}

// Cyberpunk with LowLatencyInput=2 (beta2-live-neon bug2-4d): Reflex was active, AntiLag 2 is now, Reflex markers keep
// coming. Also the Auto switch to AntiLag 2 when the game reports its FSR-FG through it. v9 cleared the reports at the
// switch and never filled them again.
static void TestSwitchToAntiLag2KeepsReflexReports()
{
    Overlay o;
    uint64_t presents = 0;

    for (uint64_t f = 1; f <= 80; f++)
        ReflexFrame(o, true, f, ++presents);

    CHECK(o.RowShown());
    const int clearsBefore = o.clears;

    for (uint64_t f = 81; f <= 200; f++)
    {
        auto step = o.Send(AntiLag2Marker(true, kSimulationStart, false), kInputAntiLag2, ++presents);
        CHECK(!step.report); // AntiLag 2's own markers don't fill them
        CHECK(step.source.input == kInputReflex && !step.source.countedIds);
        ReflexFrame(o, false, f, presents);
        CHECK(o.RowShown());
    }

    CHECK(o.clears == clearsBefore); // The switch didn't drop the reports
}

// AntiLag 2 with frame generation and no Reflex at all: its markers under counted ids
static void TestAntiLag2OnlyWithFrameGeneration()
{
    Overlay o;
    uint64_t presents = 0;

    for (uint64_t f = 1; f <= 80; f++)
    {
        auto sim = o.Send(AntiLag2Marker(true, kSimulationStart, true), kInputAntiLag2, ++presents);
        CHECK(sim.report && sim.frameId == f);
        CHECK(sim.source.input == kInputAntiLag2 && sim.source.countedIds);

        // Its present start repeats the pseudo id while no frame types come, it still ends the frame
        auto present = o.Send(AntiLag2Marker(true, kPresentStart, true, 1), kInputAntiLag2, presents);
        CHECK(present.report && present.frameId == f);
    }

    CHECK(o.RowShown());
}

// AntiLag 2 without frame generation and no Reflex: simulation starts only, no row (no fake 0.1 ms frame)
static void TestAntiLag2OnlyWithoutFrameGeneration()
{
    Overlay o;
    for (uint64_t p = 1; p <= 80; p++)
        CHECK(!o.Send(AntiLag2Marker(true, kSimulationStart, false), kInputAntiLag2, p).report);

    CHECK(o.reported == 0);
    CHECK(!o.RowShown());
}

// The game stops its Reflex markers after the switch: AntiLag 2's own (counted) take over once Reflex is quiet for
// RecentPresents presents, the reports start over once
static void TestReflexStopsAfterSwitch()
{
    Overlay o;
    uint64_t presents = 0;

    for (uint64_t f = 1; f <= 80; f++)
        ReflexFrame(o, true, f, ++presents);

    const int clearsBefore = o.clears;
    bool switched = false;

    for (int i = 0; i < 300; i++)
    {
        auto sim = o.Send(AntiLag2Marker(true, kSimulationStart, true), kInputAntiLag2, ++presents);
        o.Send(AntiLag2Marker(true, kPresentStart, true, 7), kInputAntiLag2, presents);

        if (sim.source.countedIds)
            switched = true;
        else
            CHECK(presents + 1 - 81 < LatencyReports<kInputCount>::RecentPresents);
    }

    CHECK(switched);
    CHECK(o.clears == clearsBefore + 1);
    CHECK(o.RowShown());

    // Reflex comes back: its ids again, one more start over
    for (uint64_t f = 1000; f <= 1080; f++)
        ReflexFrame(o, false, f, ++presents);

    CHECK(o.clears == clearsBefore + 2);
    CHECK(o.RowShown());
}

// Another input's markers: only supported types, a repeated one (same frame id) once, OptiScaler's contexts never
static void TestFilters()
{
    Overlay o;
    o.Send(AntiLag2Marker(true, kSimulationStart, false), kInputAntiLag2, 1);

    auto first = o.Send(ReflexMarker(false, kRenderSubmitEnd, 5), kInputAntiLag2, 1);
    auto again = o.Send(ReflexMarker(false, kRenderSubmitEnd, 5), kInputAntiLag2, 1);
    CHECK(first.report && first.frameId == 5);
    CHECK(!again.report);

    auto unsupported = ReflexMarker(false, kPresentStart, 5);
    unsupported.typeSupported = false;
    CHECK(!o.Send(unsupported, kInputAntiLag2, 1).report);

    auto local = ReflexMarker(false, kPresentStart, 6);
    local.localContext = true;
    auto step = o.Send(local, kInputAntiLag2, 1);
    CHECK(!step.report && !step.clearReports);

    // Frame id 0 from an input with ids isn't a frame
    CHECK(!o.Send(ReflexMarker(true, kSimulationStart, 0), kInputReflex, 1).report);
}

int main()
{
    TestAutoInput();
    TestReportHasFrame();
    TestReflexActive();
    TestSwitchToAntiLag2KeepsReflexReports();
    TestAntiLag2OnlyWithFrameGeneration();
    TestAntiLag2OnlyWithoutFrameGeneration();
    TestReflexStopsAfterSwitch();
    TestFilters();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
