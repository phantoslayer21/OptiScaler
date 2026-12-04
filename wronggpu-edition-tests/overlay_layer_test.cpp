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

    // One overlay frame, as MenuCommon::RenderMenu runs it through PluginApi::OverlayLayerVisibility: in the plugin's
    // RenderOverlayLayer (layerFrame) or in OptiScaler's own wrapped Present.
    void Tick(Gate& gate, bool externalOwner, uint64_t now, bool layerFrame = true)
    {
        gate.NoteOverlayFrame(layerFrame);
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
    // acks stop (the presenter stalled or was destroyed; here the frame at 2597 already went unconfirmed)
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

// WrongGPU's HWFQ order per game frame: the overlay frame (RenderOverlayLayer runs the menu tick), then Shown.
static void Frame(Gate& gate, Menu& menu, uint64_t now, bool confirm)
{
    menu.Tick(gate, true, now);
    if (confirm)
        gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, now);
}

static void TestV7StallDuringSwitch()
{
    // beta 2 RC4 live L8 (OptiScaler.log:655-658): switching the model fast -> exact stalled present for ~352 ms, so
    // no overlay frame ran; the first frame after it saw a 352 ms old Shown and closed the open menu mid-switch.
    Gate gate;
    Menu menu;
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1000);
    menu.PressMenuKey();
    uint64_t t = 1016;
    Frame(gate, menu, t, true);
    CHECK(menu.visible);
    for (int i = 0; i < 30; ++i)
        Frame(gate, menu, t += 16, true);
    CHECK(menu.visible && menu.closes == 0);
    // the switch: 400 ms with no present and no overlay frame, then the game runs on and the presenter confirms
    Frame(gate, menu, t += 400, true);
    CHECK(menu.visible && menu.closes == 0 && menu.logLines == 0);
    for (int i = 0; i < 10; ++i)
        Frame(gate, menu, t += 16, true);
    CHECK(menu.visible && menu.closes == 0);
    // a longer stall (a shader compile) is the same
    Frame(gate, menu, t += 2000, true);
    CHECK(menu.visible && menu.closes == 0 && menu.refusals == 0);
    // the menu key still closes it
    menu.PressMenuKey();
    Frame(gate, menu, t += 16, true);
    CHECK(!menu.visible && menu.closes == 0);

    // a plugin that confirms before it draws (Shown, then the overlay frame) gets through the same stall
    Gate g2;
    Menu m2;
    g2.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1000);
    m2.PressMenuKey();
    m2.Tick(g2, true, 1001);
    for (uint64_t u = 1016; u <= 1500; u += 16)
    {
        g2.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, u);
        m2.Tick(g2, true, u + 1);
    }
    g2.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1896);
    m2.Tick(g2, true, 1897);
    CHECK(m2.visible && m2.closes == 0);
}

static void TestV7PresentingWithoutConfirm()
{
    // The original protection: the presenter keeps presenting (overlay frames run) but no longer confirms that it
    // shows the layer, so the open menu would be invisible and still hold mouse and keyboard: it closes.
    Gate gate;
    Menu menu;
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1000);
    menu.PressMenuKey();
    Frame(gate, menu, 1016, true);
    CHECK(menu.visible);
    uint64_t t = 1016, closedAt = 0;
    for (int i = 0; i < 40 && menu.visible; ++i)
    {
        Frame(gate, menu, t += 16, false);
        if (!menu.visible)
            closedAt = t;
    }
    std::printf("presenting without a confirmation: the menu closed %llu ms after the last one\n",
                static_cast<unsigned long long>(closedAt - 1016));
    CHECK(!menu.visible && menu.closes == 1 && menu.logLines == 1);
    CHECK(closedAt > 1016 + kShownFreshMs && closedAt <= 1016 + kShownFreshMs + 16);
    menu.PressMenuKey();
    Frame(gate, menu, t += 16, false);
    CHECK(!menu.visible && menu.refusals == 1);

    // frames resume after a stall but the presenter no longer confirms: the first frame waits, the next one closes
    Gate g2;
    Menu m2;
    g2.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 5000);
    m2.PressMenuKey();
    Frame(g2, m2, 5016, true);
    CHECK(m2.visible);
    Frame(g2, m2, 5416, false);
    CHECK(m2.visible && m2.closes == 0);
    Frame(g2, m2, 5432, false);
    CHECK(!m2.visible && m2.closes == 1);
}

// The menu tick on both paths in one game frame. WrongGPU's bridge submits the frame first (route, then its layer frame,
// then Shown) and presents OptiScaler's swap chain after it, on the intervals it does not show itself
// (fg_asi_transport.cpp PresentInterval: Submit, then the session's PresentInterval): layer, Shown, host. The review
// (REVIEW.md P2 MUST 1) modelled host, layer, Shown; both must survive a stall.
enum class Order
{
    LayerShownHost,
    HostLayerShown,
};

static void Frame2(Gate& gate, Menu& menu, uint64_t now, bool confirm, Order order)
{
    if (order == Order::HostLayerShown)
        menu.Tick(gate, true, now, false);
    menu.Tick(gate, true, now, true);
    if (confirm)
        gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, now);
    if (order == Order::LayerShownHost)
        menu.Tick(gate, true, now, false);
}

static void TestV7TwoTicksPerFrame()
{
    for (const Order order : { Order::LayerShownHost, Order::HostLayerShown })
    {
        Gate gate;
        Menu menu;
        gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1000);
        menu.PressMenuKey();
        uint64_t t = 1016;
        Frame2(gate, menu, t, true, order);
        for (int i = 0; i < 30; ++i)
            Frame2(gate, menu, t += 16, true, order);
        CHECK(menu.visible && menu.closes == 0);
        Frame2(gate, menu, t += 352, true, order); // the L8 model switch stall
        std::printf("two ticks per frame (%s), after a 352 ms stall: visible=%d closes=%d\n",
                    order == Order::HostLayerShown ? "host, layer, Shown" : "layer, Shown, host", menu.visible ? 1 : 0,
                    menu.closes);
        CHECK(menu.visible && menu.closes == 0);
        Frame2(gate, menu, t += 2000, true, order); // a shader compile
        CHECK(menu.visible && menu.closes == 0);

        // the presenter draws the layer but no longer confirms: closed within 250 ms and a frame
        const uint64_t last = t;
        uint64_t closedAt = 0;
        for (int i = 0; i < 40 && menu.visible; ++i)
        {
            Frame2(gate, menu, t += 16, false, order);
            if (!menu.visible)
                closedAt = t;
        }
        CHECK(!menu.visible && menu.closes == 1 && closedAt > last + kShownFreshMs &&
              closedAt <= last + kShownFreshMs + 16);
    }
}

static void TestV7DeadPresenterHostPresentRuns()
{
    // The presenter dies (no layer frame, no Shown) while the game still presents OptiScaler's swap chain: the open menu
    // would be invisible and hold input, so the host frames close it within 250 ms and a frame.
    Gate gate;
    Menu menu;
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1000);
    menu.PressMenuKey();
    uint64_t t = 1016;
    for (int i = 0; i < 10; ++i, t += 16)
        Frame2(gate, menu, t, true, Order::LayerShownHost);
    CHECK(menu.visible);
    const uint64_t last = t - 16;
    uint64_t closedAt = 0;
    for (int i = 0; i < 40 && menu.visible; ++i, t += 16)
    {
        menu.Tick(gate, true, t, false);
        if (!menu.visible)
            closedAt = t;
    }
    std::printf("presenter died, host Present runs: closed %llu ms after the last confirmation\n",
                static_cast<unsigned long long>(closedAt - last));
    CHECK(!menu.visible && menu.closes == 1 && closedAt > last + kShownFreshMs &&
          closedAt <= last + kShownFreshMs + 16);
    // and after a stall with only host frames: the first host frame waits, the second closes
    Gate g2;
    Menu m2;
    g2.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 5000);
    m2.PressMenuKey();
    m2.Tick(g2, true, 5001);
    CHECK(m2.visible);
    m2.Tick(g2, true, 5400, false);
    CHECK(m2.visible);
    m2.Tick(g2, true, 5416, false);
    CHECK(!m2.visible && m2.closes == 1);
}

static void TestV7HiddenWhileOpenThenShown()
{
    // An HWFQ retry (P1) starts a new session: WrongGPU reports Hidden ("starting its overlay layer") until its first
    // layer is confirmed. The open menu closes at once and the key is refused; Shown lets the key open it again.
    Gate gate;
    Menu menu;
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1000);
    menu.PressMenuKey();
    Frame(gate, menu, 1016, true);
    CHECK(menu.visible);
    gate.Report(static_cast<uint32_t>(Visibility::Hidden), "WrongGPU HWFQ is starting its overlay layer", 1030);
    menu.Tick(gate, true, 1032);
    CHECK(!menu.visible && menu.closes == 1 && menu.logLines == 1);
    menu.PressMenuKey();
    menu.Tick(gate, true, 1048);
    CHECK(!menu.visible && menu.refusals == 1);
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, 1060);
    menu.PressMenuKey();
    Frame(gate, menu, 1064, true);
    CHECK(menu.visible);
}

static void TestV7MenuKeyDuringStall()
{
    // REVIEW.md P2 NIT 1: the key latched during a stall does not open the menu on a stale confirmation (the presenter
    // may have died in the stall); an open menu only stays on one. The next press after a fresh Shown opens it.
    Gate gate;
    Menu menu;
    uint64_t t = 1000;
    for (int i = 0; i < 10; ++i, t += 16)
        Frame(gate, menu, t, true);
    CHECK(!menu.visible);
    t += 400;
    menu.PressMenuKey();
    Frame(gate, menu, t, true);
    CHECK(!menu.visible && menu.refusals == 1);
    menu.PressMenuKey();
    Frame(gate, menu, t += 16, true);
    CHECK(menu.visible && menu.refusals == 1);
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
    TestV7StallDuringSwitch();
    TestV7PresentingWithoutConfirm();
    TestV7TwoTicksPerFrame();
    TestV7DeadPresenterHostPresentRuns();
    TestV7HiddenWhileOpenThenShown();
    TestV7MenuKeyDuringStall();
    TestV7PluginNeverAcked();
    TestV6PluginPairing();
    TestDecisionWithoutOwnerIgnoresState();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
