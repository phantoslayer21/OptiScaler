// WrongGPU edition: tests of OptiScaler/misc/WrongGpuHomePage.h, what the WrongGPU page (plugin interface 8) shows
// from the plugins' ReportHomeStatus calls. Built and run by .github/workflows/wronggpu-edition-tests.yml:
//   cl /EHsc /std:c++17 /W4 /WX /I OptiScaler/misc home_page_test.cpp

#include "WrongGpuHomePage.h"

#include <cstdint>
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

using namespace wronggpu_home;

static void TestNothingReported()
{
    Board b;
    const View v = Describe(b, 1000);
    CHECK(v.pillWord == "Idle" && v.pillSeverity == kIdle);
    CHECK(v.bar[0].value == "waiting" && v.bar[1].value == "not used" && v.bar[2].value == "off");
    CHECK(std::string(v.bar[0].label) == "Upscaling" && std::string(v.bar[1].label) == "Ray Reconstruction" &&
          std::string(v.bar[2].label) == "Frame generation");
    CHECK(v.saved && v.saveNote.empty());
    CHECK(!v.rayReconstructionUpscales);
}

static void TestNormal()
{
    Board b;
    CHECK(b.Report(kUpscaling, "Working", "Model M Fast", kOk, 100));
    CHECK(b.Report(kRayReconstruction, "Not used", "not used", kIdle, 100));
    CHECK(b.Report(kFrameGeneration, "Working", "4x", kOk, 100));
    const View v = Describe(b, 200);
    CHECK(v.pillWord == "Working" && v.pillSeverity == kOk);
    CHECK(v.bar[0].value == "Model M Fast" && v.bar[0].severity == kOk);
    CHECK(v.upscaling.word == "Working" && v.upscaling.severity == kOk);
    CHECK(v.frameGeneration.word == "Working");
    CHECK(v.bar[2].value == "4x");
}

static void TestFrameGenerationError()
{
    Board b;
    b.Report(kUpscaling, "Working", "Model M Fast", kOk, 100);
    b.Report(kFrameGeneration, "Stopped", "stopped", kError, 100);
    const View v = Describe(b, 150);
    CHECK(v.pillWord == "Problem" && v.pillSeverity == kError);
    CHECK(v.frameGeneration.word == "Stopped" && v.frameGeneration.severity == kError);
    CHECK(v.upscaling.severity == kOk); // the other card keeps its own state
}

static void TestRayReconstructionUpscales()
{
    Board b;
    b.Report(kUpscaling, "Not in use", "not in use", kIdle, 100);
    b.Report(kRayReconstruction, "Working", "Fast", kOk, 100);
    b.Report(kFrameGeneration, "Working", "4x", kOk, 100);
    const View v = Describe(b, 120);
    CHECK(v.rayReconstructionUpscales);
    CHECK(v.bar[0].value == "by Ray Reconstruction" && v.bar[0].severity == kOk);
    CHECK(v.upscaling.word == "Ray Reconstruction" && v.upscaling.severity == kOk);
    CHECK(v.bar[1].value == "Fast");
    CHECK(v.pillWord == "Working");

    // ray reconstruction preparing (a warning) does not take over the upscaling card
    b.Report(kRayReconstruction, "Preparing", "preparing", kWarning, 130);
    const View p = Describe(b, 140);
    CHECK(!p.rayReconstructionUpscales);
    CHECK(p.upscaling.word == "Not in use");
    CHECK(p.pillSeverity == kWarning && p.pillWord == "Preparing");
}

static void TestSwitchingIsTheWarningWord()
{
    Board b;
    b.Report(kUpscaling, "Switching", "to Model K", kWarning, 100);
    b.Report(kFrameGeneration, "Working", "4x", kOk, 100);
    const View v = Describe(b, 110);
    CHECK(v.pillSeverity == kWarning && v.pillWord == "Switching");
    b.Report(kUpscaling, "", "x", kWarning, 120);
    CHECK(Describe(b, 125).pillWord == "Attention");
}

static void TestStaleReportsExpireButSavingStays()
{
    Board b;
    b.Report(kFrameGeneration, "Stopped", "stopped", kError, 100);
    b.Report(kSaving, "Not saved", "the settings file couldn't be written", kError, 100);
    CHECK(Describe(b, 100 + kStaleMs).pillSeverity == kError);
    const View late = Describe(b, 101 + kStaleMs);
    CHECK(late.pillSeverity == kIdle && late.bar[2].value == "off");
    CHECK(!late.saved && late.saveNote == "the settings file couldn't be written");
    b.Report(kSaving, "Saved", "", kOk, 5000);
    CHECK(Describe(b, 99999).saved);
}

static void TestBadReports()
{
    Board b;
    CHECK(!b.Report(kSlotCount, "x", "y", kOk, 1));
    CHECK(!b.Report(kUpscaling, "x", "y", 5, 1));
    CHECK(b.Report(kUpscaling, nullptr, nullptr, kAuto, 1)); // auto counts as idle, null strings as empty
    CHECK(b.Get(kUpscaling).severity == kIdle && b.Get(kUpscaling).word.empty());
}

static void TestEntryNames()
{
    CHECK(EntryNameMatches("WrongGPU Model K##3.1.0", "WrongGPU Model K"));
    CHECK(EntryNameMatches("WrongGPU Model M", "WrongGPU Model M"));
    CHECK(!EntryNameMatches("WrongGPU Model K##3.1.0", "WrongGPU Model"));
    CHECK(!EntryNameMatches("WrongGPU Model K##3.1.0", "WrongGPU Model K#"));
    CHECK(!EntryNameMatches("WrongGPU Model M", "WrongGPU Model L"));
    CHECK(!EntryNameMatches(nullptr, "x"));
    CHECK(!EntryNameMatches("x", ""));
}

static void TestSegmentClicks()
{
    CHECK(AcceptSegmentClick(0, 1, 3, kSegmentNormal));
    CHECK(AcceptSegmentClick(0, 2, 3, kSegmentPick)); // picking the model that can't run again is allowed
    CHECK(!AcceptSegmentClick(0, 0, 3, kSegmentRunning));
    CHECK(!AcceptSegmentClick(0, 2, 3, kSegmentUnavailable));
    CHECK(!AcceptSegmentClick(0, 3, 3, kSegmentNormal));
    CHECK(!AcceptSegmentClick(0, -1, 3, kSegmentNormal));
}

static void TestLayout()
{
    CHECK(CardsSideBySide(600.0f, 1.0f));
    CHECK(!CardsSideBySide(500.0f, 1.0f));
    CHECK(CardsSideBySide(780.0f, 1.3f));
    CHECK(!CardsSideBySide(700.0f, 1.3f));
}

static void TestSidebarForms()
{
    using V = std::vector<std::string>;
    // SR: the custom upscaler's name with OptiScaler's ratio, the mode from the page when it names the same model
    CHECK(SidebarForms("WrongGPU Model M (2.00)", "Model M Fast") ==
          V({ "WrongGPU Model M (2.00)", "Model M (2.00)", "Model M Fast", "M Fast", "Model M", "M" }));
    // the page names another model (a switch, or another upscaler runs): its mode is not used
    CHECK(SidebarForms("WrongGPU Model M (2.00)", "Switching to Model K") ==
          V({ "WrongGPU Model M (2.00)", "Model M (2.00)", "Model M", "M" }));
    CHECK(SidebarForms("WrongGPU Model M (2.00)", "Model MX") ==
          V({ "WrongGPU Model M (2.00)", "Model M (2.00)", "Model M", "M" }));
    CHECK(SidebarForms("WrongGPU RR Accurate") == V({ "WrongGPU RR Accurate", "RR Accurate", "RR" }));
    // words in brackets are kept (only a number is OptiScaler's ratio)
    CHECK(SidebarForms("WrongGPU RR (preparing...)") ==
          V({ "WrongGPU RR (preparing...)", "RR (preparing...)", "RR" }));
    // FG: the state alone, then its first word
    CHECK(SidebarForms("WrongGPU 4x Precise") == V({ "WrongGPU 4x Precise", "4x Precise", "4x" }));
    CHECK(SidebarForms("WrongGPU 2.9x Compatible") == V({ "WrongGPU 2.9x Compatible", "2.9x Compatible", "2.9x" }));
    CHECK(SidebarForms("WrongGPU Stopped") == V({ "WrongGPU Stopped", "Stopped" }));
    // other names stay whole
    CHECK(SidebarForms("FSR 3.1 (1.50)") == V({ "FSR 3.1 (1.50)", "FSR 3.1", "FSR" }));
    CHECK(SidebarForms("").empty());
}

int main()
{
    TestNothingReported();
    TestNormal();
    TestFrameGenerationError();
    TestRayReconstructionUpscales();
    TestSwitchingIsTheWarningWord();
    TestStaleReportsExpireButSavingStays();
    TestBadReports();
    TestEntryNames();
    TestSegmentClicks();
    TestLayout();
    TestSidebarForms();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
