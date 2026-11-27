// WrongGPU edition: tests of OptiScaler/misc/WrongGpuHostEvent.h (what the version box does with WrongGPU's result, and
// the list order of WrongGPU's model entries against the copied wg_model_entries.h). Built and run by
// .github/workflows/wronggpu-edition-tests.yml:  cl /EHsc /std:c++17 /I OptiScaler/misc host_event_test.cpp

#include "WrongGpuHostEvent.h"
#include "../OptiScaler/plugins/ExternalFrameGeneration.h"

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
