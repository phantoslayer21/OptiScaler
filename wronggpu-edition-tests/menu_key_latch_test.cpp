// WrongGPU edition: tests of OptiScaler/misc/WrongGpuKeyLatch.h with the overlay gate of WrongGpuOverlayLayer.h: the
// menu key on the overlay layer path (plugin interface 7). Built and run by
// .github/workflows/wronggpu-edition-tests.yml:  cl /EHsc /std:c++17 /I OptiScaler/misc menu_key_latch_test.cpp
// The input frame below follows MenuCommon::RenderMenu and OptiInput: BeginFrame and the shortcut check, the overlay
// gate and the menu toggle, then EndFrame, which clears the one-frame Released flags. Key events come from the game's
// thread at any point of the frame; on HWFQ the menu key's release landed after the check, before EndFrame.

#include "WrongGpuKeyLatch.h"
#include "WrongGpuOverlayLayer.h"

#include <cstdint>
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

using namespace WrongGpuOverlay;
using WrongGpuInput::ReleaseLatch;

constexpr int kMenuKey = 0x2D; // VK_INSERT, OptiScaler's default menu key
constexpr int kFpsKey = 0x21;  // VK_PRIOR

// OptiInput's key state for the keys used here, the way SetKeyDown / SetKeyUp(StateOnly) / EndFrame keep it
struct Input
{
    bool down[256] = {};
    bool released[256] = {}; // one input frame
    ReleaseLatch latch;
    uint64_t frame = 0;

    void KeyDown(int vk) { down[vk] = true; }
    void KeyUp(int vk)
    {
        if (down[vk])
        {
            released[vk] = true;
            latch.NoteRelease(vk, frame);
        }
        down[vk] = false;
    }
    void EndFrame()
    {
        for (bool& r : released)
            r = false;
        ++frame;
    }
};

// MenuCommon's side: the shortcut check, the overlay gate, the toggle, the input block (an open menu blocks input)
struct Menu
{
    bool visible = false;
    bool blocksInput = false;
    bool shortcutsOn = true; // false while a key is being bound or in the debounce after it
    int refusals = 0;
    int fpsToggles = 0;

    void Frame(Input& in, const Gate& gate, bool externalOwner, uint64_t nowMs)
    {
        bool menuKey = false;
        if (shortcutsOn)
        {
            menuKey = in.latch.Consume(kMenuKey, in.frame);
            fpsToggles += in.latch.Consume(kFpsKey, in.frame) ? 1 : 0;
        }
        else
        {
            in.latch.Consume(kMenuKey, in.frame);
            in.latch.Consume(kFpsKey, in.frame);
        }

        const MenuTick tick = ApplyMenuTick(visible, menuKey, gate.Evaluate(externalOwner, nowMs));
        refusals += tick.refused ? 1 : 0;
        if (tick.visible && !visible)
            in.latch.Clear(); // ResetMenuInputTransientState on open
        visible = tick.visible;
        blocksInput = visible; // EndFrame(_isVisible): the block follows the menu
    }
};

// The HWFQ plugin confirms every frame that it shows the layer
static Gate ShownGate(uint64_t nowMs)
{
    Gate gate;
    gate.Report(static_cast<uint32_t>(Visibility::Shown), nullptr, nowMs);
    return gate;
}

// One game frame on the layer path; `late` key events arrive after the shortcut check and before EndFrame
template <typename Late> static void LayerFrame(Input& in, Menu& menu, uint64_t& nowMs, Late late)
{
    nowMs += 11;
    const Gate gate = ShownGate(nowMs);
    menu.Frame(in, gate, true, nowMs);
    late(in);
    in.EndFrame();
}

static void Idle(Input&) {}

static void TestLayerPathReleaseAfterCheckOpensAndCloses()
{
    Input in;
    Menu menu;
    uint64_t now = 1000;

    LayerFrame(in, menu, now, [](Input& i) { i.KeyDown(kMenuKey); });
    for (int n = 0; n < 7; n++)
        LayerFrame(in, menu, now, Idle);
    CHECK(!menu.visible);
    LayerFrame(in, menu, now, [](Input& i) { i.KeyUp(kMenuKey); }); // the release lands after this frame's check
    CHECK(!menu.visible);
    CHECK(!menu.blocksInput);
    LayerFrame(in, menu, now, Idle); // next frame: the kept release opens the menu
    CHECK(menu.visible);
    CHECK(menu.blocksInput);
    LayerFrame(in, menu, now, Idle);
    CHECK(menu.visible); // exactly one toggle per release

    LayerFrame(in, menu, now, [](Input& i) { i.KeyDown(kMenuKey); });
    LayerFrame(in, menu, now, [](Input& i) { i.KeyUp(kMenuKey); });
    CHECK(menu.visible);
    LayerFrame(in, menu, now, Idle); // a second release closes it
    CHECK(!menu.visible);
    CHECK(!menu.blocksInput);
    LayerFrame(in, menu, now, Idle);
    CHECK(!menu.visible);
}

// The DXGI order (key events before the check) still opens on the same frame and toggles once
static void TestReleaseBeforeCheckTogglesOnce()
{
    Input in;
    Menu menu;
    uint64_t now = 1000;

    in.KeyDown(kMenuKey);
    in.KeyUp(kMenuKey);
    LayerFrame(in, menu, now, Idle);
    CHECK(menu.visible);
    LayerFrame(in, menu, now, Idle);
    CHECK(menu.visible);
    in.KeyDown(kMenuKey);
    in.KeyUp(kMenuKey);
    LayerFrame(in, menu, now, Idle);
    CHECK(!menu.visible);
}

// Layer not shown: the key is used up, the menu stays closed, input is never blocked, nothing opens later
static void TestHiddenLayerRefusesAndNeverBlocks()
{
    Input in;
    Menu menu;
    Gate hidden;
    hidden.Report(static_cast<uint32_t>(Visibility::Hidden), "OptiScaler could not draw its overlay", 1000);

    in.KeyDown(kMenuKey);
    menu.Frame(in, hidden, true, 1000);
    in.KeyUp(kMenuKey); // after the check
    in.EndFrame();
    menu.Frame(in, hidden, true, 1011);
    in.EndFrame();
    CHECK(!menu.visible);
    CHECK(!menu.blocksInput);
    CHECK(menu.refusals == 1);

    const Gate shown = ShownGate(1022); // the layer comes back: the old release does not open the menu
    menu.Frame(in, shown, true, 1022);
    in.EndFrame();
    CHECK(!menu.visible);
    CHECK(!menu.blocksInput);
}

// A release while shortcuts are off (binding a key, the debounce after it) is dropped, not used when they come back
static void TestReleaseWhileShortcutsOffIsDropped()
{
    Input in;
    Menu menu;
    uint64_t now = 1000;

    menu.shortcutsOn = false;
    LayerFrame(in, menu, now, [](Input& i) { i.KeyDown(kMenuKey); });
    LayerFrame(in, menu, now, [](Input& i) { i.KeyUp(kMenuKey); });
    LayerFrame(in, menu, now, Idle);
    menu.shortcutsOn = true;
    LayerFrame(in, menu, now, Idle);
    CHECK(!menu.visible);
}

// Opening the menu drops other keys' releases from before it opened (they belong to the menu from now on)
static void TestOpenClearsPendingReleases()
{
    Input in;
    Menu menu;
    uint64_t now = 1000;

    in.KeyDown(kMenuKey);
    in.KeyUp(kMenuKey);
    LayerFrame(in, menu, now,
               [](Input& i)
               {
                   i.KeyDown(kMenuKey); // a key bounce after the opening check
                   i.KeyUp(kMenuKey);
               });
    CHECK(menu.visible);
    LayerFrame(in, menu, now, Idle);
    CHECK(menu.visible == false); // the bounce is a real second release after the open: it closes
    CHECK(menu.fpsToggles == 0);

    // both released before the check: each shortcut takes its own release, once, before the open clears the rest
    in.KeyDown(kFpsKey);
    in.KeyUp(kFpsKey);
    in.KeyDown(kMenuKey);
    in.KeyUp(kMenuKey);
    LayerFrame(in, menu, now, Idle);
    CHECK(menu.visible);
    CHECK(menu.fpsToggles == 1); // taken by its own check before the open, once
    LayerFrame(in, menu, now, Idle);
    CHECK(menu.fpsToggles == 1);
}

static void TestLatchBasics()
{
    ReleaseLatch latch;
    uint64_t late = 99;
    CHECK(!latch.Consume(kMenuKey, 5, &late));
    latch.NoteRelease(kMenuKey, 5);
    CHECK(latch.Consume(kMenuKey, 6, &late));
    CHECK(late == 1);
    CHECK(!latch.Consume(kMenuKey, 6, &late));
    latch.NoteRelease(kMenuKey, 7);
    CHECK(latch.Consume(kMenuKey, 7, &late));
    CHECK(late == 0);
    latch.NoteRelease(0, 1);
    latch.NoteRelease(256, 1);
    latch.NoteRelease(-1, 1);
    CHECK(!latch.Consume(0, 2));
    CHECK(!latch.Consume(256, 2));
    latch.NoteRelease(kFpsKey, 3);
    latch.Clear();
    CHECK(!latch.Consume(kFpsKey, 3));
}

int main()
{
    TestLatchBasics();
    TestLayerPathReleaseAfterCheckOpensAndCloses();
    TestReleaseBeforeCheckTogglesOnce();
    TestHiddenLayerRefusesAndNeverBlocks();
    TestReleaseWhileShortcutsOffIsDropped();
    TestOpenClearsPendingReleases();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
