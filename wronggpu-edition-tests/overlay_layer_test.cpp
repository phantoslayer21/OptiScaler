// WrongGPU edition: tests of OptiScaler/misc/WrongGpuOverlayLayer.h (plugin interface 7: the menu opens and captures
// input only while OptiScaler's overlay layer is visible to the player). Built and run by
// .github/workflows/wronggpu-edition-tests.yml:  cl /EHsc /std:c++17 /I OptiScaler/misc overlay_layer_test.cpp
// An open menu is what blocks mouse, keyboard and cursor input (menu/input/input_system.cpp: the blocking policy
// applies only while MenuVisible), so "input unblocked" below is "the menu stayed closed".

#include "WrongGpuOverlayLayer.h"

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

using namespace WrongGpuOverlay;

// The menu as the render tick drives it: the menu key latched since the last tick, then one tick.
struct Menu
{
    bool visible = false;
    bool keyLatched = false;
    int refusals = 0, closes = 0;
    RefusalLog log;
    int logLines = 0;

    void PressMenuKey() { keyLatched = true; }

    void Tick(const Gate& gate, bool externalOwner, uint64_t now)
    {
        const Decision d = gate.Evaluate(externalOwner, now);
        const MenuTick t = ApplyMenuTick(visible, keyLatched, d);
        keyLatched = false;
        visible = t.visible;
        if (t.refused || t.closed)
        {
            refusals += t.refused ? 1 : 0;
            closes += t.closed ? 1 : 0;
            if (log.Should(d.reason, now))
                ++logLines;
        }
    }
};

static void TestNoExternalOwner()
{
    Gate gate;
    Menu menu;
    menu.PressMenuKey();
    menu.Tick(gate, false, 1000);
    CHECK(menu.visible); // plain OptiScaler: unchanged
    menu.PressMenuKey();
    menu.Tick(gate, false, 1016);
    CHECK(!menu.visible);
}

static void TestV7PluginHidden()
{
    // HWFQ owns the window and the plugin cannot draw the layer: key + one tick leaves the menu closed, input unblocked.
    Gate gate;
    gate.Report(static_cast<uint32_t>(Visibility::Hidden), "WrongGPU HWFQ could not create the overlay layer", 1000);
    Menu menu;
    menu.PressMenuKey();
    menu.Tick(gate, true, 1001);
    CHECK(!menu.visible);
    CHECK(menu.refusals == 1 && menu.logLines == 1);
    const Decision d = gate.Evaluate(true, 1001);
    CHECK(!d.visible && d.reason == "WrongGPU HWFQ could not create the overlay layer");

    // pressing again and again logs one line per 5 s, not one per press
    for (int i = 0; i < 20; ++i)
    {
        menu.PressMenuKey();
        menu.Tick(gate, true, 1100 + i * 100);
    }
    CHECK(!menu.visible && menu.refusals == 21 && menu.logLines == 1);
    menu.PressMenuKey();
    menu.Tick(gate, true, 1001 + kRefusalLogIntervalMs);
    CHECK(menu.logLines == 2);
}

static void TestV7PluginShownAck()
{
    // The sink acks: the menu opens; the ack goes stale: the open menu closes (input released) and stays closed.
    Gate gate;
    Menu menu;
    menu.PressMenuKey();
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 2000);
    menu.Tick(gate, true, 2010);
    CHECK(menu.visible);
    for (uint64_t t = 2020; t <= 2600; t += 16)
    {
        gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, t);
        menu.Tick(gate, true, t + 1);
    }
    CHECK(menu.visible && menu.closes == 0);
    // acks stop (the presenter stalled or was destroyed)
    menu.Tick(gate, true, 2596 + kShownFreshMs + 1);
    CHECK(!menu.visible && menu.closes == 1 && menu.logLines == 1);
    menu.PressMenuKey();
    menu.Tick(gate, true, 3000);
    CHECK(!menu.visible && menu.refusals == 1);
    // the ack comes back: the menu opens again
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 3100);
    menu.PressMenuKey();
    menu.Tick(gate, true, 3101);
    CHECK(menu.visible);
    // the plugin falls back to DXGI: the host's Present is shown again
    gate.Report(static_cast<uint32_t>(Visibility::HostPresent), nullptr, 3200);
    menu.Tick(gate, true, 9999);
    CHECK(menu.visible);
}

static void TestV7PluginNeverAcked()
{
    // A version 7 plugin that reported Shown never (the first tick of an HWFQ session): refused.
    Gate gate;
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 0);
    Menu menu;
    menu.PressMenuKey();
    menu.Tick(gate, true, 500);
    CHECK(!menu.visible && menu.refusals == 1);
    // out-of-range states are treated as hidden
    gate.Report(77, nullptr, 600);
    const Decision d = gate.Evaluate(true, 600);
    CHECK(!d.visible && !d.reason.empty());
}

static void TestV6PluginPairing()
{
    // A WrongGPU 0.7.0 RC plugin (interface 6) on this host: its generating report names HWFQ.
    Gate gate;
    gate.NoteFrameGenerationReport(true, "4x", "Generating 4x, preset C, HWFQ");
    Menu menu;
    menu.PressMenuKey();
    menu.Tick(gate, true, 1000);
    CHECK(!menu.visible && menu.refusals == 1 && menu.logLines == 1);
    // pausing the game (real frames only) keeps HWFQ on screen: still refused
    gate.NoteFrameGenerationReport(false, "Real only", "Real frames only: no generated images presented");
    menu.PressMenuKey();
    menu.Tick(gate, true, 1100);
    CHECK(!menu.visible);
    // the same plugin on DXGI: the menu works as in version 6
    gate.NoteFrameGenerationReport(true, "4x", "Generating 4x, preset C, DXGI tearing");
    menu.PressMenuKey();
    menu.Tick(gate, true, 1200);
    CHECK(menu.visible);
    // released FG output: nothing is remembered
    gate.NoteFrameGenerationReport(true, "4x", "Generating 4x, preset C, HWFQ");
    gate.Reset();
    CHECK(gate.Evaluate(true, 1300).visible);

    // a version 7 report wins over the version 6 heuristic
    Gate g7;
    g7.NoteFrameGenerationReport(true, "4x", "Generating 4x, preset C, HWFQ");
    g7.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 5000);
    CHECK(g7.Evaluate(true, 5100).visible);

    CHECK(NamesHardwareFlipQueue("Generating 4x, preset C, HWFQ"));
    CHECK(NamesHardwareFlipQueue("HWFQ (hardware flip queue)"));
    CHECK(NamesHardwareFlipQueue("Windows composition, hardware flip queue"));
    CHECK(!NamesHardwareFlipQueue("Generating 4x, preset C, DXGI tearing"));
    CHECK(!NamesHardwareFlipQueue("NOHWFQX"));
    CHECK(!NamesHardwareFlipQueue(""));
}

static void TestDecisionWithoutOwnerIgnoresState()
{
    Gate gate;
    gate.Report(static_cast<uint32_t>(Visibility::Hidden), "x", 10);
    CHECK(gate.Evaluate(false, 20).visible);
}

int main()
{
    TestNoExternalOwner();
    TestV7PluginHidden();
    TestV7PluginShownAck();
    TestV7PluginNeverAcked();
    TestV6PluginPairing();
    TestDecisionWithoutOwnerIgnoresState();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
