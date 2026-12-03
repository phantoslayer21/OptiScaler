// WrongGPU edition: tests of OptiScaler/misc/WrongGpuFrameGenTime.h (plugin interface 9: the "Frame Gen Time"
// readout of the FPS overlay and the menu). Built and run by .github/workflows/wronggpu-edition-tests.yml:
//   cl /EHsc /std:c++17 /I OptiScaler/misc frame_gen_time_test.cpp

#include "WrongGpuFrameGenTime.h"

#include <cmath>
#include <cstdio>
#include <string>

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

using namespace WrongGpuFrameGenTime;

static void TestHiddenWithoutOwner()
{
    // Plain OptiScaler (no external FG owner): no row, no menu line, whatever was reported
    const Report r = Report::Make(3.2f, 3, 1000);
    const Shown s = Evaluate(false, true, r, 1100);
    CHECK(s.state == State::Hidden);
    Average avg;
    CHECK(MenuLine(s, avg).empty());
}

static void TestNotAvailableCases()
{
    Average avg;
    // Owner, but not generating (WrongGPU FG off, Waiting, real only)
    {
        const Shown s = Evaluate(true, false, Report::Make(3.2f, 3, 1000), 1100);
        CHECK(s.state == State::NotAvailable && ValueText(s) == "n/a" && AverageText(s, avg).empty());
        CHECK(MenuLine(s, avg) == "Frame gen GPU time: n/a");
    }
    // Generating, never reported (a plugin before interface 9, or a WrongGPU build without the timer)
    {
        const Shown s = Evaluate(true, true, Report {}, 5000);
        CHECK(s.state == State::NotAvailable && ValueText(s) == "n/a");
    }
    // Reported 0 (the plugin had no measured frame in its window): n/a, never "0.00 ms"
    {
        const Shown s = Evaluate(true, true, Report::Make(0.0f, 3, 1000), 1100);
        CHECK(s.state == State::NotAvailable && ValueText(s).find("0.00") == std::string::npos);
    }
    // Invalid numbers are not shown
    CHECK(Evaluate(true, true, Report::Make(NAN, 3, 1000), 1100).state == State::NotAvailable);
    CHECK(Evaluate(true, true, Report::Make(INFINITY, 3, 1000), 1100).state == State::NotAvailable);
    CHECK(Evaluate(true, true, Report::Make(-1.0f, 3, 1000), 1100).state == State::NotAvailable);
    CHECK(Evaluate(true, true, Report::Make(5000.0f, 3, 1000), 1100).state == State::NotAvailable);
    // Stale: older than 500 ms
    CHECK(Evaluate(true, true, Report::Make(3.2f, 3, 1000), 1500).state == State::Available);
    CHECK(Evaluate(true, true, Report::Make(3.2f, 3, 1000), 1501).state == State::NotAvailable);
    // A clock that went backwards does not keep an old value alive
    CHECK(Evaluate(true, true, Report::Make(3.2f, 3, 1000), 900).state == State::NotAvailable);
}

static void TestAvailableFormatting()
{
    Average avg;
    const Shown s = Evaluate(true, true, Report::Make(3.214f, 3, 1000), 1100);
    CHECK(s.state == State::Available && s.generatedImages == 3);
    CHECK(ValueText(s) == "3.21 ms");
    // Nothing averaged yet: no "Avg" in the overlay, the menu takes the value itself
    CHECK(AverageText(s, avg).empty());
    CHECK(MenuLine(s, avg) == "Frame gen GPU time: 3.21ms (avg: 3.21ms)");
    avg.Push(3.0f);
    avg.Push(4.0f);
    CHECK(AverageText(s, avg) == "3.50 ms");
    CHECK(MenuLine(s, avg) == "Frame gen GPU time: 3.21ms (avg: 3.50ms)");
}

static void TestAverageRingAndReset()
{
    Average avg;
    CHECK(avg.Empty());
    // Bad values are skipped
    avg.Push(0.0f);
    avg.Push(-2.0f);
    avg.Push(NAN);
    CHECK(avg.Empty());
    // The ring keeps the last kSize values
    for (int i = 0; i < Average::kSize; ++i)
        avg.Push(1.0f);
    CHECK(std::fabs(avg.Value() - 1.0) < 1e-9);
    for (int i = 0; i < Average::kSize; ++i)
        avg.Push(5.0f);
    CHECK(std::fabs(avg.Value() - 5.0) < 1e-6);
    // Going to n/a starts over (the host calls Reset): an old session never mixes in
    avg.Reset();
    CHECK(avg.Empty() && avg.Value() == 0.0);
    avg.Push(2.0f);
    CHECK(std::fabs(avg.Value() - 2.0) < 1e-9);
}

int main()
{
    TestHiddenWithoutOwner();
    TestNotAvailableCases();
    TestAvailableFormatting();
    TestAverageRingAndReset();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
