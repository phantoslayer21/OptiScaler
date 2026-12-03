// WrongGPU edition: tests of OptiScaler/misc/WrongGpuLatencyReports.h (which low latency input fills the reports behind
// the FPS overlay's "Low latency timings" row, how markers go into them, which report the row shows, and when the Auto
// input takes AntiLag 2). Built and run by .github/workflows/wronggpu-edition-tests.yml:
//   cl /EHsc /std:c++17 /I OptiScaler/misc latency_reports_test.cpp
//
// Overlay::Send is InputCommon::report_marker's glue (clear the 70 reports on a step that says so, ApplyMarker into the
// marker's slot), Overlay::RowShown and NotMeasured are get_timing_data's (LatestReportRange with NVAPI_BUFFER_SIZE 64,
// the source without frame ids). Everything they call is the shipped header.

#include "WrongGpuLatencyReports.h"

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
using Reports = LatencyReports<kInputCount>;

// FrameReport's fields (low_latency/ll_util.h), which ApplyMarker and LatestReportRange use by name
struct Report
{
    uint64_t frameID;
    uint64_t inputSampleTime;
    uint64_t simStartTime;
    uint64_t simEndTime;
    uint64_t renderSubmitStartTime;
    uint64_t renderSubmitEndTime;
    uint64_t presentStartTime;
    uint64_t presentEndTime;
    uint64_t driverStartTime;
    uint64_t driverEndTime;
    uint64_t osRenderQueueStartTime;
    uint64_t osRenderQueueEndTime;
    uint64_t gpuRenderStartTime;
    uint64_t gpuRenderEndTime;
    uint32_t gpuActiveRenderTimeUs;
    uint32_t gpuFrameTimeUs;
};

struct Overlay
{
    Reports reports;
    Report ring[70] {};
    ReportClock clock {};
    uint64_t now = 1000;
    int clears = 0;
    int reported = 0;

    LatencyReportStep Send(const LatencyMarker& marker, uint32_t active, uint64_t presents)
    {
        auto step = reports.Take(marker, active, presents);

        if (step.clearReports)
        {
            for (auto& r : ring)
                r = Report {};
            clears++;
        }

        if (step.report)
        {
            now += 500;
            ApplyMarker(ring[step.frameId % 70], step.frameId, marker.type, now, clock);
            reported++;
        }

        return step;
    }

    bool RowShown() const
    {
        ReportRange range;
        return LatestReportRange(ring, 64, range);
    }

    bool NotMeasured() const { return reports.Source().noFrameIds; }
};

static LatencyMarker ReflexMarker(bool active, size_t type, uint64_t frameId)
{
    LatencyMarker m;
    m.input = kInputReflex;
    m.active = active;
    m.typeSupported = true;
    m.type = type;
    m.frameId = frameId;
    return m;
}

// AntiLag 2: its sleep sends a simulation start with frame id 0; with frame generation (struct v2) also present start
// markers with its pseudo frame id
static LatencyMarker AntiLag2Marker(size_t type, bool frameGeneration, uint64_t pseudoId = 0)
{
    LatencyMarker m;
    m.input = kInputAntiLag2;
    m.active = true;
    m.noFrameId = true;
    m.typeSupported = type == kSimulationStart || (frameGeneration && type == kPresentStart);
    m.type = type;
    m.frameId = type == kPresentStart ? pseudoId : 0;
    return m;
}

static void ReflexFrame(Overlay& o, bool active, uint64_t frameId, uint64_t presents)
{
    for (size_t type :
         { kSimulationStart, kSimulationEnd, kRenderSubmitStart, kRenderSubmitEnd, kPresentStart, kPresentEnd })
    {
        o.Send(ReflexMarker(active, type, frameId), active ? kInputReflex : kInputAntiLag2, presents);
    }
}

static void TestWithinPresents()
{
    CHECK(!WithinPresents(0, 100, 120));
    CHECK(WithinPresents(101, 100, 120));  // Seen at present 100
    CHECK(WithinPresents(102, 100, 120));  // Another thread already saw present 101
    CHECK(WithinPresents(5000, 100, 120)); // Far newer, still not old
    CHECK(WithinPresents(1, 119, 120));
    CHECK(!WithinPresents(1, 120, 120));
}

static void TestAutoInput()
{
    // The game's FSR-FG reports its frames through AntiLag 2: Auto takes it, as upstream
    CHECK(AutoTakesFrameGenerationAntiLag2(true, true, false));
    // Not while WrongGPU's frame generation holds
    CHECK(!AutoTakesFrameGenerationAntiLag2(true, true, true));
    CHECK(!AutoTakesFrameGenerationAntiLag2(true, false, false));
    CHECK(!AutoTakesFrameGenerationAntiLag2(false, true, false));
}

// The generating flag drops for a few presents: Auto stays off AntiLag 2 until it stayed off SteadyPresents presents
static void TestExternalFrameGenerationHold()
{
    ExternalFrameGenerationHold hold;
    CHECK(!hold.Holds(0));

    uint64_t p = 0;
    for (; p < 300; p++)
        hold.Update(true, p);

    // Off for 5, on for 1, a few times: Auto never goes back to AntiLag 2 in between
    int flaps = 0;
    for (int round = 0; round < 10; round++)
    {
        for (int i = 0; i < 5; i++, p++)
        {
            hold.Update(false, p);
            if (AutoTakesFrameGenerationAntiLag2(true, true, hold.Holds(p)))
                flaps++;
        }

        hold.Update(true, p++);
    }

    CHECK(flaps == 0);

    // Off for good: back to AntiLag 2 only after SteadyPresents
    const uint64_t lastOn = p - 1;
    for (; p < lastOn + ExternalFrameGenerationHold::SteadyPresents; p++)
    {
        hold.Update(false, p);
        CHECK(hold.Holds(p));
    }

    hold.Update(false, p);
    CHECK(!hold.Holds(p));

    // A present thread ahead of the reader counts as generating now
    ExternalFrameGenerationHold ahead;
    ahead.Update(true, 501);
    CHECK(ahead.Holds(500));
}

static void TestReportHasFrame()
{
    CHECK(!ReportHasFrame(0, 0, 0, 0, 0, 0));
    CHECK(!ReportHasFrame(5000, 0, 0, 0, 0, 0)); // A simulation start alone, the old 0.1 ms row
    CHECK(ReportHasFrame(5000, 0, 0, 0, 9000, 0));
    CHECK(ReportHasFrame(1, 2, 3, 4, 5, 6));
}

// ApplyMarker and LatestReportRange on their own: a frame's markers, then the row's range
static void TestReportMapping()
{
    Report ring[70] {};
    ReportClock clock {};

    ApplyMarker(ring[5], 5, kSimulationStart, 1000, clock);
    ApplyMarker(ring[5], 5, kPresentEnd, 9000, clock);
    CHECK(ring[5].frameID == 5 && ring[5].simStartTime == 1000 && ring[5].presentEndTime == 9000);
    CHECK(ring[5].driverEndTime == 9100);

    // An older frame in the slot starts over
    ApplyMarker(ring[5], 75, kSimulationStart, 20000, clock);
    CHECK(ring[5].frameID == 75 && ring[5].presentEndTime == 0);

    // The time between the two simulation starts before this marker
    ApplyMarker(ring[6], 76, kSimulationStart, 30000, clock);
    CHECK(ring[6].gpuFrameTimeUs == 19000);

    // Newest at slot 69, the row shows slot (69 + 64) % 70 = 63
    Report full[70] {};
    ReportClock c2 {};
    for (uint64_t f = 1; f <= 69; f++)
    {
        ApplyMarker(full[f], f, kSimulationStart, f * 10000, c2);
        ApplyMarker(full[f], f, kPresentEnd, f * 10000 + 4000, c2);
    }

    ReportRange range;
    CHECK(LatestReportRange(full, 64, range));
    CHECK(range.index == 63 && range.start == 630000 && range.end == 634100);
}

// Reflex active with FG off: the row shows, as in v9
static void TestReflexActive()
{
    Overlay o;
    for (uint64_t f = 1; f <= 80; f++)
        ReflexFrame(o, true, f, f);

    CHECK(o.RowShown());
    CHECK(!o.NotMeasured());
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
        auto step = o.Send(AntiLag2Marker(kSimulationStart, true), kInputAntiLag2, ++presents);
        CHECK(!step.report); // AntiLag 2's own markers don't fill them
        CHECK(step.source.input == kInputReflex && !step.source.noFrameIds);
        ReflexFrame(o, false, f, presents);
        CHECK(o.RowShown());
    }

    CHECK(o.clears == clearsBefore); // The switch didn't drop the reports
}

// Review case A: Reflex active, another thread noted a newer present than the one this marker loaded
static void TestRaceActiveReflex()
{
    Reports r;
    r.Take(ReflexMarker(true, kSimulationStart, 50), kInputReflex, 100);
    r.Take(ReflexMarker(true, kSimulationEnd, 50), kInputReflex, 101);
    auto a = r.Take(ReflexMarker(true, kRenderSubmitStart, 50), kInputReflex, 100);
    CHECK(!a.clearReports && a.report);
}

// Review case C (the bug's case): AntiLag 2 active, Reflex inactive. A Reflex marker on the render thread noted present
// 101, the AntiLag 2 simulation start on the game thread loaded 100 just before. v10 first take: the recency check
// wrapped, the source flipped to AntiLag 2 and back, clearing the reports twice.
static void TestRaceAntiLag2Active()
{
    Reports r;
    r.Take(ReflexMarker(false, kSimulationStart, 50), kInputAntiLag2, 99);
    r.Take(ReflexMarker(false, kPresentStart, 50), kInputAntiLag2, 101);
    auto a = r.Take(AntiLag2Marker(kSimulationStart, true), kInputAntiLag2, 100);
    auto b = r.Take(ReflexMarker(false, kPresentEnd, 50), kInputAntiLag2, 101);
    CHECK(!a.clearReports && !b.clearReports);
    CHECK(a.source.input == kInputReflex && b.source.input == kInputReflex);
    CHECK(b.report);
}

// Present counts out of order across threads, in a whole session: no source flips, the row stays
static void TestOutOfOrderPresentCounts()
{
    Overlay o;
    uint64_t presents = 1000;

    for (uint64_t f = 1; f <= 80; f++)
        ReflexFrame(o, true, f, ++presents);

    const int clearsBefore = o.clears;

    for (uint64_t f = 81; f <= 400; f++)
    {
        presents += 2;
        // Render thread ahead, game thread a few presents behind, then the other way
        o.Send(ReflexMarker(false, kSimulationStart, f), kInputAntiLag2, presents + (f % 3));
        o.Send(AntiLag2Marker(kSimulationStart, true), kInputAntiLag2, presents - (f % 4));
        o.Send(ReflexMarker(false, kSimulationEnd, f), kInputAntiLag2, presents - (f % 5));
        o.Send(ReflexMarker(false, kPresentStart, f), kInputAntiLag2, presents + 3);
        o.Send(AntiLag2Marker(kPresentStart, true, 1), kInputAntiLag2, presents - 2);
        o.Send(ReflexMarker(false, kPresentEnd, f), kInputAntiLag2, presents);
        CHECK(o.RowShown());
    }

    CHECK(o.clears == clearsBefore);
}

// Review case B: Reflex active and quiet past RecentPresents (a menu) while another input with frame ids sends without
// one: Reflex stays the source with ids, its reports stay, no wrong "not measured" label
static void TestQuietReflex()
{
    Reports r;
    r.Take(ReflexMarker(true, kSimulationStart, 1), kInputReflex, 1);

    LatencyMarker ue;
    ue.input = kInputUeLowLatency;
    ue.typeSupported = true;
    auto s = r.Take(ue, kInputReflex, 200);

    CHECK(s.source.input == kInputReflex && !s.source.noFrameIds);
    CHECK(!s.clearReports);
    CHECK(!r.Source().noFrameIds);

    // Reflex comes back: same source, nothing cleared
    auto back = r.Take(ReflexMarker(true, kSimulationStart, 2), kInputReflex, 201);
    CHECK(!back.clearReports && back.report);
}

// The game's frame ids start over (a load): the reports start over once, the row comes back with the new ids, old high
// ids don't keep it on a stale frame. Small steps back (markers out of order) don't count.
static void TestFrameIdRestart()
{
    Overlay o;
    uint64_t presents = 0;

    for (uint64_t f = 5000; f < 5080; f++)
        ReflexFrame(o, true, f, ++presents);

    CHECK(o.RowShown());
    int clears = o.clears;

    // A marker of a frame a few back
    CHECK(!o.Send(ReflexMarker(true, kPresentEnd, 5075), kInputReflex, presents).clearReports);
    CHECK(o.clears == clears);

    auto restart = o.Send(ReflexMarker(true, kSimulationStart, 1), kInputReflex, ++presents);
    CHECK(restart.clearReports && restart.report);
    CHECK(o.clears == clears + 1);

    for (uint64_t f = 2; f <= 80; f++)
        ReflexFrame(o, true, f, ++presents);

    CHECK(o.clears == clears + 1);
    CHECK(o.RowShown());

    ReportRange range;
    CHECK(LatestReportRange(o.ring, 64, range) && o.ring[range.index].frameID == 74);
}

// AntiLag 2 alone with frame generation, pipelined: it sleeps for frame N+1 before it ends rendering frame N. No frame
// can be paired from that, nothing is reported and the row says the timings aren't measured, never a number.
static void TestAntiLag2OnlyPipelined()
{
    Overlay o;
    uint64_t presents = 0;

    o.Send(AntiLag2Marker(kSimulationStart, true), kInputAntiLag2, ++presents);
    for (uint64_t f = 1; f <= 100; f++)
    {
        o.Send(AntiLag2Marker(kSimulationStart, true), kInputAntiLag2, ++presents);              // Frame f + 1
        auto present = o.Send(AntiLag2Marker(kPresentStart, true, f), kInputAntiLag2, presents); // Frame f
        CHECK(!present.report);
        CHECK(present.source.input == kInputAntiLag2 && present.source.noFrameIds);
    }

    CHECK(o.reported == 0);
    CHECK(!o.RowShown());
    CHECK(o.NotMeasured());
}

// AntiLag 2 alone without frame generation: the same, simulation starts only
static void TestAntiLag2OnlyWithoutFrameGeneration()
{
    Overlay o;
    for (uint64_t p = 1; p <= 80; p++)
        CHECK(!o.Send(AntiLag2Marker(kSimulationStart, false), kInputAntiLag2, p).report);

    CHECK(o.reported == 0);
    CHECK(!o.RowShown());
    CHECK(o.NotMeasured());
}

// The game stops its Reflex markers after the switch: once Reflex is quiet for RecentPresents presents the row says
// "not measured" (one start over), Reflex coming back fills it again (one more)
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
        auto sim = o.Send(AntiLag2Marker(kSimulationStart, true), kInputAntiLag2, ++presents);
        o.Send(AntiLag2Marker(kPresentStart, true, 7), kInputAntiLag2, presents);

        if (sim.source.noFrameIds)
            switched = true;
        else
            CHECK(WithinPresents(81, presents, Reports::RecentPresents));
    }

    CHECK(switched);
    CHECK(o.clears == clearsBefore + 1);
    CHECK(o.NotMeasured() && !o.RowShown());

    for (uint64_t f = 1000; f <= 1080; f++)
        ReflexFrame(o, false, f, ++presents);

    CHECK(o.clears == clearsBefore + 2);
    CHECK(!o.NotMeasured() && o.RowShown());
}

// Another input's markers: only supported types, a repeated one (same frame id) once, OptiScaler's contexts never
static void TestFilters()
{
    Overlay o;
    o.Send(AntiLag2Marker(kSimulationStart, false), kInputAntiLag2, 1);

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
    TestWithinPresents();
    TestAutoInput();
    TestExternalFrameGenerationHold();
    TestReportHasFrame();
    TestReportMapping();
    TestReflexActive();
    TestSwitchToAntiLag2KeepsReflexReports();
    TestRaceActiveReflex();
    TestRaceAntiLag2Active();
    TestOutOfOrderPresentCounts();
    TestQuietReflex();
    TestFrameIdRestart();
    TestAntiLag2OnlyPipelined();
    TestAntiLag2OnlyWithoutFrameGeneration();
    TestReflexStopsAfterSwitch();
    TestFilters();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
