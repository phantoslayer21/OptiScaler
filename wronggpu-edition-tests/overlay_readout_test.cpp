// WrongGPU edition: tests of OptiScaler/misc/WrongGpuOverlayReadout.h (what the FPS overlay and the menu read out while
// WrongGPU's frame generation owns the FG output; beta 2 live checks C2b, C2c, C3c and C4). Built and run by
// .github/workflows/wronggpu-edition-tests.yml:  cl /EHsc /std:c++17 /I OptiScaler/misc overlay_readout_test.cpp

#include "WrongGpuOverlayReadout.h"

#include <cmath>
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

using namespace WrongGpuReadout;

static bool Near(double a, double b) { return std::fabs(a - b) < 1e-6; }

// Bug (a): "Upscaler Time: 0.00 ms" whenever WrongGPU FG was loaded (Precise, Compatible, Waiting, turned off in the
// game). Before the fix only the host's Present read the timer, and it never does while a plugin owns the FG output.
static void TestUpscalerTimeHasExactlyOneReader()
{
    for (int owner = 0; owner < 2; ++owner)
        for (int willPresent = 0; willPresent < 2; ++willPresent)
            for (int optiFg = 0; optiFg < 2; ++optiFg)
            {
                const bool atPresent = UpscalerTimeReadAtPresent(owner != 0, willPresent != 0, optiFg != 0);
                const bool atEvaluate = UpscalerTimeReadAtEvaluate(owner != 0, true);
                // Never both (the timer's ring is not shared between threads)
                CHECK(!(atPresent && atEvaluate));
                // With a plugin owning FG the game's thread reads it, whatever the plugin's state (Waiting, off,
                // generating): the owner does not change with those
                if (owner)
                    CHECK(atEvaluate && !atPresent);
                // Without one: as upstream, the host's Present unless OptiScaler's own FG runs (FG_Hooks reads it)
                if (!owner)
                    CHECK(!atEvaluate && atPresent == (willPresent && !optiFg));
            }

    // No game queue known yet (no swap chain): nothing to read the timestamp frequency from, no read
    CHECK(!UpscalerTimeReadAtEvaluate(true, false));
    CHECK(!UpscalerTimeReadAtEvaluate(false, false));
}

// Bug (b): Precise showed the game's frame time (11.42 ms, Avg 85.7) where Compatible showed the screen's (2.84 ms,
// Avg 327.8). Both now show what reaches the screen.
static void TestFrameTimeIsTheScreensUnderBothPresenters()
{
    // Compatible: the host's Present runs for every image, the measured interval already is the screen's
    CHECK(Near(ShownFrameTimeMs(2.84, false, true, 327.8f, 81.3f), 2.84));

    // Precise at 4x: one overlay frame per game frame (11.42 ms at 85.5 fps game, 342.1 shown)
    const double precise = ShownFrameTimeMs(11.42, true, true, 342.1f, 85.5f);
    CHECK(Near(precise, 11.42 * 85.5 / 342.1));
    CHECK(precise > 2.8 && precise < 2.9);

    // A game hitch stays visible (scaled, not flattened to the rate)
    const double hitch = ShownFrameTimeMs(40.0, true, true, 342.1f, 85.5f);
    CHECK(hitch > 9.9 && hitch < 10.1);

    // Average over a steady run equals 1000 / shown fps
    double sum = 0.0;
    for (int i = 0; i < 100; ++i)
        sum += ShownFrameTimeMs(1000.0 / 85.5, true, true, 342.0f, 85.5f);
    CHECK(std::fabs(1000.0 / (sum / 100.0) - 342.0) < 0.01);

    // Base rate unknown: the shown rate alone
    CHECK(Near(ShownFrameTimeMs(11.42, true, true, 320.0f, 0.0f), 1000.0 / 320.0));

    // Not generating (Waiting, real only, off): the measured game frame time is what reaches the screen
    CHECK(Near(ShownFrameTimeMs(7.77, true, false, 130.9f, 130.9f), 7.77));
    // No rate reported (stale report, or a plugin before version 6)
    CHECK(Near(ShownFrameTimeMs(11.42, true, true, 0.0f, 85.5f), 11.42));
    CHECK(Near(ShownFrameTimeMs(11.42, true, true, NAN, 85.5f), 11.42));
    CHECK(Near(ShownFrameTimeMs(11.42, true, true, INFINITY, 85.5f), 11.42));
    // A base rate above the shown rate is not trusted as a ratio (never stretch the frame time)
    CHECK(Near(ShownFrameTimeMs(11.42, true, true, 80.0f, 85.5f), 1000.0 / 80.0));
    // First overlay frame (nothing measured yet)
    CHECK(Near(ShownFrameTimeMs(0.0, true, true, 320.0f, 80.0f), 1000.0 / 320.0));
}

// Bug (c): "Unknown | AMD Radeon RX 9070 XT" with ray reconstruction (the plugin's RR creates no OptiScaler upscaler)
enum class Api
{
    DX11,
    DX12,
    Vulkan,
    NotSelected
};

static void TestHeaderApi()
{
    // RR only: no upscaler set the API, the swap chain did
    CHECK(HeaderApi(Api::NotSelected, Api::DX12, Api::NotSelected) == Api::DX12);
    // The upscaler's API wins when there is one (DX11 game on a DX12 interop swap chain stays D3D11)
    CHECK(HeaderApi(Api::DX11, Api::DX12, Api::NotSelected) == Api::DX11);
    CHECK(HeaderApi(Api::DX12, Api::NotSelected, Api::NotSelected) == Api::DX12);
    CHECK(HeaderApi(Api::Vulkan, Api::Vulkan, Api::NotSelected) == Api::Vulkan);
    // Neither known yet: still unknown (no guess)
    CHECK(HeaderApi(Api::NotSelected, Api::NotSelected, Api::NotSelected) == Api::NotSelected);
}

int main()
{
    TestUpscalerTimeHasExactlyOneReader();
    TestFrameTimeIsTheScreensUnderBothPresenters();
    TestHeaderApi();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
