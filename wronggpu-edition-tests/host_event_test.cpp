// WrongGPU edition: tests of OptiScaler/misc/WrongGpuHostEvent.h (what the version box does with WrongGPU's result, and
// the list order of WrongGPU's model entries against the copied wg_model_entries.h). Built and run by
// .github/workflows/wronggpu-edition-tests.yml:  cl /EHsc /std:c++17 /I OptiScaler/misc host_event_test.cpp

#include "WrongGpuHostEvent.h"
#include "../OptiScaler/plugins/ExternalFrameGeneration.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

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

static int32_t g_lastVersion = 0;
static int32_t FakeHostSelected(uint64_t versionId)
{
    g_lastVersion = static_cast<int32_t>(versionId);
    return versionId == 7 ? 1 : versionId == 9 ? -1 : 0;
}

static void TestExternalFrameGeneration()
{
    using Claim = ExternalFrameGenerationOwner::ClaimResult;
    ExternalFrameGenerationOwner owner;
    int first = 0;
    int second = 0;

    CHECK(owner.Claim(&first) == Claim::Accepted);
    CHECK(owner.Claim(&first) == Claim::Accepted);
    CHECK(owner.HasPlugin());
    CHECK(owner.Claim(&second) == Claim::Busy);
    CHECK(!owner.Release(&second) && !owner.ReserveNative());
    CHECK(owner.Release(&first) && !owner.HasPlugin());
    CHECK(owner.Claim(&second) == Claim::Accepted);
    owner.NoteSwapChainCreation();
    CHECK(owner.Claim(&second) == Claim::Accepted);
    CHECK(owner.Release(&second) && !owner.HasPlugin());
    CHECK(owner.Claim(&first) == Claim::SwapChainStarted);
    CHECK(owner.ReserveNative());
    CHECK(owner.Claim(&first) == Claim::Busy);

    CHECK(IsExternalFrameGenerationFresh(100, 600));
    CHECK(!IsExternalFrameGenerationFresh(100, 601));
    CHECK(!IsExternalFrameGenerationFresh(0, 100));
    CHECK(!IsExternalFrameGenerationFresh(600, 100));

    const auto realOnly = ExternalFrameGenerationActivity::FromReport(false, 240.0f, 40.0f);
    CHECK(!realOnly.generating && realOnly.PresentsPerBase() == 1);
    CHECK(realOnly.BaseIntervalUs(240.0f) == 4167);

    for (uint32_t multiplier : { 4u, 5u, 6u })
    {
        const auto generating = ExternalFrameGenerationActivity::FromReport(true, 40.0f * multiplier, 40.0f);
        CHECK(generating.generating && generating.PresentsPerBase() == multiplier);
        CHECK(generating.BaseIntervalUs(40.0f * multiplier) == 25000);
        CHECK(10 * generating.PresentsPerBase() >= 10 * multiplier);
        CHECK(20 * generating.PresentsPerBase() >= 20 * multiplier);
    }

    const auto fractional = ExternalFrameGenerationActivity::FromReport(true, 200.0f, 55.0f);
    CHECK(fractional.PresentsPerBase() == 4);
    CHECK(fractional.BaseIntervalUs(150.0f) == 24242);
    CHECK(fractional.BaseIntervalUs(0.0f) == 0);
    CHECK(ExternalFrameGenerationActivity::FromReport(true, 0.0f, 0.0f).PresentsPerBase() == 2);

    // R3A-6 / R3A-9: quantized ratio with hysteresis absorbs +/-5-7% window jitter without re-applying limits,
    // while real multiplier transitions and drops update cleanly.
    {
        ExternalFrameGenerationRatioFilter filter;
        CHECK(filter.Update(true, 120.0f, 40.0f) == 3.0);
        const auto baseUs = ExternalFrameGenerationActivity{ true, filter.Current() }.BaseIntervalUs(120.0f);
        const float baseReflex = 120.0f / static_cast<float>(filter.Current());
        for (float outFps : { 116.0f, 124.0f, 115.0f, 126.0f, 118.0f, 122.0f })
        {
            CHECK(filter.Update(true, outFps, 40.0f) == 3.0);
            const ExternalFrameGenerationActivity act { true, filter.Current() };
            CHECK(act.BaseIntervalUs(120.0f) == baseUs);
            CHECK(120.0f / static_cast<float>(filter.Current()) == baseReflex);
        }
        // Invalid/zero rate while already active keeps current ratio instead of snapping to 2.0.
        CHECK(filter.Update(true, 0.0f, 0.0f) == 3.0);
        // Real multiplier transition 3x -> 4x updates immediately (quantized to 0.05).
        CHECK(filter.Update(true, 160.0f, 40.0f) == 4.0);
        // Jitter at 4x (+/-7%) stays locked at 4.0.
        CHECK(filter.Update(true, 152.0f, 40.0f) == 4.0);
        CHECK(filter.Update(true, 168.0f, 40.0f) == 4.0);
        // Real sustained drop 4.0 -> 3.2 updates immediately.
        CHECK(filter.Update(true, 128.0f, 40.0f) == 3.2);
        // Generating -> false resets to 1.0.
        CHECK(filter.Update(false, 128.0f, 40.0f) == 1.0 && filter.Current() == 1.0);
    }

    // R3A-2 / R3A-4 / R3A-7 / R3A-11: ExternalFrameGenerationState coordinates claim+install atomicity against
    // swap-chain creation, keeps ownership gates (native FG + native GPU timers) closed across report transitions
    // until release, and stabilizes activity reports.
    {
        ExternalFrameGenerationState state;
        int pluginA = 0;
        CHECK(state.AllowsNativeFg() && state.AllowsNativeGpuTimers());

        // Atomic ordering: while pluginA holds the install gate (claim + transport install), swap-chain creation on
        // another thread blocks until install finishes, so creation never races past an incomplete transport.
        std::atomic<bool> inGate { false };
        std::atomic<bool> installFinished { false };
        std::atomic<bool> creationSawFinishedInstall { false };
        std::thread installer([&]() {
            auto gate = state.AcquireInstallGate();
            CHECK(state.Report(&pluginA, "WrongGPU", "Waiting", nullptr, "DLSS FG", 0.0f, 0.0f, false, 1000) ==
                  Claim::Accepted);
            inGate.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            installFinished.store(true, std::memory_order_release);
            CHECK(state.Report(&pluginA, "WrongGPU", "Waiting", "Waiting", "DLSS FG", 0.0f, 0.0f, false, 1040) ==
                  Claim::Accepted);
        });
        while (!inGate.load(std::memory_order_acquire))
            std::this_thread::yield();
        std::thread creator([&]() {
            state.NoteSwapChainCreation();
            creationSawFinishedInstall.store(installFinished.load(std::memory_order_acquire),
                                             std::memory_order_release);
        });
        installer.join();
        creator.join();
        CHECK(creationSawFinishedInstall.load());
        CHECK(state.HasOwner());

        // R3A-4 / R3A-7 / R3A-11: across Generating -> RealOnly -> Waiting -> Stale, ownership gates stay closed
        // (native FG off, native GPU timers off) while fallback limiter activity tracks only fresh generating reports.
        CHECK(state.Report(&pluginA, "WrongGPU", "3x", "Generating 3x", "DLSS FG", 120.0f, 40.0f, true, 2000) ==
              Claim::Accepted);
        CHECK(!state.AllowsNativeFg() && !state.AllowsNativeGpuTimers());
        CHECK(state.Activity(2100).generating && state.Activity(2100).outputPerBase == 3.0);
        // Jittered report keeps quantized ratio at 3.0.
        CHECK(state.Report(&pluginA, "WrongGPU", "3x", "Generating 3x", "DLSS FG", 124.0f, 40.0f, true, 2200) ==
              Claim::Accepted);
        CHECK(state.Activity(2250).outputPerBase == 3.0);
        // Real-only transition: fallback limiter resumes (!generating), but native FG and native timers stay blocked!
        CHECK(state.Report(&pluginA, "WrongGPU", "Real only", "Real frames only", "DLSS FG", 0.0f, 0.0f, false, 2300) ==
              Claim::Accepted);
        CHECK(!state.Activity(2350).generating);
        CHECK(!state.AllowsNativeFg() && !state.AllowsNativeGpuTimers());
        // Stale report (> 500 ms): fallback limiter resumes, native FG and native timers still stay blocked!
        CHECK(state.Report(&pluginA, "WrongGPU", "3x", "Generating 3x", "DLSS FG", 120.0f, 40.0f, true, 3000) ==
              Claim::Accepted);
        CHECK(!state.Activity(3501).generating);
        CHECK(!state.AllowsNativeFg() && !state.AllowsNativeGpuTimers());
        // Release restores native FG and native GPU timer reads, and refuses late re-claim after swap-chain creation.
        CHECK(state.Report(&pluginA, nullptr, nullptr, nullptr, nullptr, 0.0f, 0.0f, false, 3600) == Claim::Accepted);
        CHECK(!state.HasOwner() && state.AllowsNativeFg() && state.AllowsNativeGpuTimers());
        CHECK(state.Report(&pluginA, "WrongGPU", "Waiting", nullptr, "DLSS FG", 0.0f, 0.0f, false, 3700) ==
              Claim::SwapChainStarted);
    }

    // R3A-2: same-thread reentrant NoteSwapChainCreation during an unconfirmed install does not deadlock and
    // revokes the pending claim on post-install confirmation.
    {
        ExternalFrameGenerationState state;
        int pluginB = 0;
        {
            auto gate = state.AcquireInstallGate();
            CHECK(state.Report(&pluginB, "WrongGPU", "Waiting", nullptr, "DLSS FG", 0.0f, 0.0f, false, 1000) ==
                  Claim::Accepted);
            state.NoteSwapChainCreation();
            CHECK(state.Report(&pluginB, "WrongGPU", "Waiting", "Waiting", "DLSS FG", 0.0f, 0.0f, false, 1010) ==
                  Claim::SwapChainStarted);
        }
        CHECK(!state.HasOwner() && state.AllowsNativeFg() && state.AllowsNativeGpuTimers());
    }
}

int main()
{
    TestExternalFrameGeneration();
    // 1: this model runs from now on: recreate, also when the entry was already selected
    auto a = OnVersionSelected(2, 2, 1);
    CHECK(a.setIndex && a.recreate && !a.notSaved);
    a = OnVersionSelected(0, 2, 1);
    CHECK(a.setIndex && a.recreate && !a.notSaved);
    // 0: as before: a new entry recreates, the entry already selected does nothing
    a = OnVersionSelected(0, 2, 0);
    CHECK(a.setIndex && a.recreate && !a.notSaved);
    a = OnVersionSelected(2, 2, 0);
    CHECK(!a.setIndex && !a.recreate && !a.notSaved);
    // negative: not saved: nothing changes (no new index, no recreate), the player is told
    for (int32_t r : { -1, -2, -3 })
    {
        a = OnVersionSelected(0, 2, r);
        CHECK(!a.setIndex && !a.recreate && a.notSaved);
        a = OnVersionSelected(2, 2, r);
        CHECK(!a.setIndex && !a.recreate && a.notSaved);
    }

    // the export: called when found, 0 without it
    CHECK(CallHostSelected([]() -> PfnHostSelected { return nullptr; }, 7) == 0);
    CHECK(CallHostSelected([]() -> PfnHostSelected { return &FakeHostSelected; }, 7) == 1 && g_lastVersion == 7);
    CHECK(CallHostSelected([]() -> PfnHostSelected { return &FakeHostSelected; }, 9) == -1 && g_lastVersion == 9);

    // the names WrongGPU's dll lists
    CHECK(ModelOfName("WrongGPU Model K##3.1.0") == 'K' && ModelOfName("WrongGPU Model M") == 'M');
    CHECK(ModelOfName("WrongGPU Model Q") == 0 && ModelOfName("FSR 3.1.4") == 0 && ModelOfName(nullptr) == 0);
    CHECK(ModelOfName("WrongGPU Model LX") == 0);

    // the list order against wg_model_entries.h: M, then K, then L, as each build lists them (AMD's versions follow)
    CHECK(ListOrderMatches({ "WrongGPU Model M##3.1.0", "WrongGPU Model K##3.1.0", "WrongGPU Model L##3.1.0", "3.1.5" }));
    CHECK(ListOrderMatches({ "WrongGPU Model M##3.1.0", "WrongGPU Model L##3.1.0", "3.1.5", "2.3.4" }));
    CHECK(ListOrderMatches({ "WrongGPU Model M##3.1.0", "WrongGPU Model K##3.1.0" }));
    CHECK(ListOrderMatches({ "FSR 3.1.4", "FSR 2.3.4" }));  // not WrongGPU's dll
    CHECK(!ListOrderMatches({ "WrongGPU Model K##3.1.0", "WrongGPU Model M##3.1.0" }));
    CHECK(!ListOrderMatches({ "WrongGPU Model M##3.1.0", "WrongGPU Model L##3.1.0", "WrongGPU Model K##3.1.0" }));
    CHECK(!ListOrderMatches({ "3.1.5", "WrongGPU Model M##3.1.0" }));

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
