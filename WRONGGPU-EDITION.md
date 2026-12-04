# OptiScaler, WrongGPU edition

This branch is OptiScaler with a few changes for the WrongGPU upscaler. It is built from OptiScaler's
2026-10-30 nightly (commit `e7e3872d`, "10.0.0-dev") and is licensed like OptiScaler itself: GPL-3.0
(see `LICENSE`). All credit for OptiScaler goes to its authors.

## Changes on top of `e7e3872d`

1. **Custom upscalers go by their own names.** A custom upscaler (`OptiScaler\custom\<name>\`) is shown
   with its own name: the version box is labelled with the custom upscaler's name, its versions are listed
   without an "FSR" prefix, the FPS overlay, the status line and the shader times show the custom upscaler's
   name, and the FSR-only panels (FSR 4 presets / models / color space, debug view, FSR 3.1 presets, FSR 3
   manual tuning) are hidden for it.
2. **Plugin interface.** A port of OptiScaler's own `plugin-api` branch (commit `f24ebc05` by FakeMichau)
   onto this nightly: an ASI plugin can add its own tab to the menu.
3. **Plugin interface, version 2.** Two calls appended to that interface: `RegisterCustomCard` (a card at the
   top of the Custom tab, the tab the menu opens on, shown in every upscaler state) and `ReportUpscaler` (an
   upscaler a plugin runs itself, ray reconstruction for example, reports its name and GPU time; the FPS
   overlay, the footer and the sidebar show it while none of OptiScaler's own upscalers runs). The WrongGPU RR
   plugin uses them for its Ray reconstruction box and its frame time.
4. **Plugin interface, versions 3 to 5.** Version 3: Streamline routes (a plugin handles named functions of
   the game's Streamline interposer, also for games that load it at run time). Version 4: ray reconstruction
   for games that call NGX directly (`RegisterNgxRayReconstruction`). Version 5:
   `BeginExternalCommandListWork` / `EndExternalCommandListWork` bracket work a plugin records into the game's
   command list; at the end OptiScaler puts back the game's root state (the same restore it does after its own
   upscalers: RestoreComputeSignature / RestoreGraphicSignature / ExtendedStateRestore). Games that do not
   rebind their compute root signature after an upscaler call (RE Engine, Resident Evil Requiem) need it. The
   version 4 provider's evaluate is bracketed the same way.
5. **Diagnostics, off by default.** `[Hotfix] DredDiagnostics=true` (D3D12 DRED breadcrumbs and page-fault
   data, dumped once when the device is removed) and `[Hotfix] NullRootViewFix=true` (null root views logged
   and replaced by a zero buffer).
6. **The player's selection in the version box is told to the upscaler.** When the player selects a version in
   the version box, the upscaler's DLL is told first, through `WrongGpuHostSelectedV1(versionId)`, if it
   exports it (WrongGPU's FFX DLL does, and records a selection of one of its models as the player's model
   choice). The result decides (`OptiScaler/misc/WrongGpuHostEvent.h`, `OnVersionSelected`): 1, the selected
   model runs from now on: the upscaler is recreated, also when the entry was already selected (the model that
   ran may have been chosen elsewhere, in WrongGPU's launcher or menu plugin); 0, nothing changed for WrongGPU:
   as before, a new entry recreates the upscaler; negative, not saved: nothing changes (no new index, no
   recreate) and a notification says "Not saved, try again". The call is made only for a selection in the
   menu, never for the index read from `OptiScaler.ini`. A DLL without the export is never called. The order of
   WrongGPU's model entries in the list its DLL returns (the index this box stores is a position in that list)
   is WrongGPU's `wg_model_entries.h`, copied byte for byte to `OptiScaler/include/wronggpu/` (WrongGPU's CI
   checks the copy); a list in another order is logged. `wronggpu-edition-tests/host_event_test.cpp` tests both,
   built and run by the `WrongGPU edition tests` workflow.

7. **Plugin interface, version 6.** A plugin can claim Frame Generation output with
   `ReportFrameGeneration`. Its input and output appear in the Frame Gen tab, its state appears in the sidebar,
   and the FPS overlay shows its output and base rates when available. Active status and rates expire when updates
   stop. Configured native FG reserves the host first. A plugin can export `OptiPluginPrepareASI` to defer hook
   installation until `OptiPluginInit` can claim the output before swap-chain creation. A plugin can release
   its claim. The host also releases it if plugin initialization fails or declines. While a fresh report shows
   generated output, the external owner paces output and three OptiScaler pacing paths are paused: FSR Anti-Lag 2.0
   sleep pacing, FSR Anti-Lag 2.0's FPS cap, and OptiScaler's fallback Present limiter (including under Anti-Lag 2).
   All three resume automatically when generation stops or when the latest report is older than 500 ms. For an
   active FPS cap while external FG generates under Anti-Lag 2, use the in-game cap, a driver limiter / Radeon Chill,
   or a low-latency / limiter output mode other than Anti-Lag 2 (other active low-latency limiters apply the
   configured cap to output FPS using a stabilized output-to-base ratio).
   While an external owner holds the claim, OptiScaler keeps its own FG enablement off and skips synthetic
   game-FG present markers and native upscaler GPU timing reads on the external presenter queue (re-enabled if
   the claim is released). Upscalers can still report their own GPU timings.
   `RegisterFrameGenSection` adds controls below the Frame Gen tab's input and output rows with the existing
   plugin widgets.

8. **D3D12 tearing overlay composition and presenter latency fixes.** When an external FG plugin owns a D3D12
   tearing flip swap chain, `WrappedIDXGISwapChain4` provides shadow composition buffers so `MenuOverlayDx`
   composites menu blur and ImGui onto the shadow image and atomically copies the finished image into the real
   back buffer in the same command list before `Present`, keeping the live back buffer from ever holding an
   un-overlaid frame. `MenuOverlayDx` rotates across all 16 command allocators and blur SRV slots rather than
   stalling on 3-buffer wraparound behind pending producer fences, `ImGui_ImplDX12` records font/texture uploads
   inline on the menu command list without blocking the present queue, optional input-module probing is
   throttled, and the Low Latency active input/output rows wrap cleanly inside the Latency tab.

9. **Plugin interface, version 7: the overlay layer for a plugin that shows the images itself.** A plugin that owns
   the FG output and presents through a surface of its own (WrongGPU's HWFQ presenter never presents the swap chain
   OptiScaler wraps) calls `RenderOverlayLayer` once per game frame instead of OptiScaler's Present: OptiScaler runs
   its overlay frame there (menu key and menu input, FPS overlay, notifications) and draws the result into the
   plugin's texture (cleared to transparent, premultiplied alpha, in the swap chain's colour encoding: SDR, HDR10 PQ
   or scRGB) on its own command list executed on the plugin's queue, then signals the plugin's fence and reports the
   drawn rectangle. The plugin composites it onto every image it shows, never onto frame generation's inputs. The
   menu blur is off there (the layer has no game image to blur). `ReportOverlayVisibility` says who shows the layer:
   OptiScaler's own Present (`HostPresent`, the default), the plugin (`Shown`, repeated at least every 100 ms), or
   nobody (`Hidden`, with a reason). The menu opens and captures mouse, keyboard and cursor only while the layer is
   visible (HostPresent, or Shown younger than 250 ms; an open menu also stays while fewer than 2 overlay frames of each
   path, the plugin's layer and OptiScaler's own Present, ran since it: a game stall such as a model switch runs no
   overlay frame, so the first frames after it wait for the confirmation that follows the layer frame); otherwise the
   menu key does not open it, an open menu closes, input is never blocked, and OptiScaler logs
   `menu: not opened, <reason>` (one line per reason, then at most one per 5 s). A plugin before version 7 never reports
   visibility: while its last generating FG status names the hardware flip queue (WrongGPU 0.7.0 RC builds send
   `Generating 4x, preset C, HWFQ`), the layer counts as not visible; on DXGI it works as in version 6.
   `OptiScaler/misc/WrongGpuOverlayLayer.h` holds that logic;
   `wronggpu-edition-tests/overlay_layer_test.cpp` tests it (menu key plus one render tick, both version pairings),
   built and run by the `WrongGPU edition tests` workflow. `ImGui_ImplDX12_SelectRenderTargetFormat` keeps an ImGui
   pipeline for a second render target format (an FP16 layer under an HDR10 swap chain).
   `ReportFrameGenerationSeverity` (ok, warning, idle, error) colours the FG owner's sidebar row, so the colour no
   longer depends on matching the state text; without it the version 6 rule applies.
   Shortcut keys (menu, FPS, FG): a key release is kept until the shortcut check takes it
   (`OptiScaler/misc/WrongGpuKeyLatch.h`, `OptiInput::ConsumeKeyRelease`). Before, a release lived for one input frame,
   and one that the game's thread delivered after that frame's check was cleared unseen; on the layer path the menu
   key never opened the menu. Releases while shortcuts are off (binding a key, its debounce) are dropped.
   `wronggpu-edition-tests/menu_key_latch_test.cpp` tests it.

10. **Plugin interface, version 8: the WrongGPU page.** While a plugin registered a home card (`RegisterHomeCard`),
    the menu opens on a "WrongGPU" page, the first entry of the sidebar (OptiScaler's own tabs follow, unchanged): a
    status bar on top (a state pill, then Upscaling, Ray Reconstruction and Frame generation, from the plugins'
    `ReportHomeStatus`; a report older than 2 s no longer shows), then two cards, Upscaling and Frame generation, each with
    the plugins' content (in their `order`) and an Advanced drawer. While Ray Reconstruction reports OK, the Upscaling
    card's chip and status bar entry say Ray Reconstruction upscales. The page's footer says "Saved for this game" (or
    "Not saved: ...", from the plugins' `OptiHome_Saving` reports) instead of the Save Settings button; OptiScaler's own
    tabs keep the button. The sidebar entry carries the page's worst state as a dot, and the FG row of the sidebar shows
    only the state when the name and the state don't fit. New widgets for the cards: `Segmented` (with RUNNING, LOADING,
    YOUR PICK and NOT SET UP item states), `Toggle`, `PrimaryButton`, `Badge`, `Heading`, `ProgressIndeterminate`,
    `LockedValue`, `Step`. `UpscalerEntry` / `SelectUpscalerEntry` reach the version box of the custom upscaler by entry
    name: a pick there is the version box's own pick (the upscaler's dll is told first, item 6), and a display-only
    selection moves the stored entry to the model that runs, so the box never names another model than the one in use.
    The menu is 780 wide (was 680) so the two cards fit side by side; below 560 x menu scale they stack. The page is
    `OptiScaler/menu/WrongGpuPage.cpp` (ImGui only), its logic `OptiScaler/misc/WrongGpuHomePage.h`, tested by
    `wronggpu-edition-tests/home_page_test.cpp`. Fields were only appended to the table (version 7's 41 fields keep
    their offsets).

11. **The low latency timings stay when the low latency input changes to AntiLag 2.** The FPS overlay's "Low
    latency timings" row needs reports with frame ids. AntiLag 2 has none, so the row vanished once AntiLag 2 became
    the input (chosen in the menu, or by the Auto input when the game reports its frame generation through it), even
    while the game kept sending its Reflex markers. Now the reports come from the active input when it sends frame ids,
    otherwise from the first input that does (Reflex, XeLL, UE, OptiScaler's Streamline). They start over only when
    that source changes or the game's frame ids start over (a load), not with every input switch
    (`Low latency timings from: <input>` in the log). An input with frame ids that goes quiet (Reflex in a menu) stays
    the source. When AntiLag 2 is the input and no other input sends frame ids, the row reads "Low latency timings:
    not measured (AntiLag 2)" instead of a time: its sleep and end of rendering calls carry no frame ids, and a game
    that sleeps for the next frame before it ends rendering this one would pair them into a plausible but wrong
    "whole frame", so no number is shown. A report needs two of the game's markers to show a frame (a simulation
    start alone showed 0.1 ms). With AntiLag 2 the input and the game's Reflex markers still coming, the game's own
    Reflex GetLatency call now gets those Reflex reports instead of NotEnoughReports. While a plugin's frame generation
    generates (WrongGPU's), and for 120 presents after it last did, the Auto input doesn't take AntiLag 2 for the
    frame generation the game reports through it: the plugin's frames are the ones shown and its AntiLag 2 pacing is
    paused (item 7), and a short drop in the plugin's report doesn't make the input flap. The logic (input choice,
    report mapping, the report the row shows) is `OptiScaler/misc/WrongGpuLatencyReports.h`, tested by
    `wronggpu-edition-tests/latency_reports_test.cpp`.
12. **The FPS overlay and the menu read right while a plugin's frame generation owns the FG output.** (a) The
    upscaler time read 0.00 ms as soon as WrongGPU's FG was loaded (generating, waiting, or turned off in the game):
    the host's Present leaves the upscaler's GPU timer alone then (item 8), and nothing else read it. The DX12
    upscaler call now reads it on the game's thread, before that frame's timer starts, while a plugin owns the FG
    output; Present reads it otherwise, as before (never both). The detailed per-pass times are still read only by
    Present. (b) The frame time, its average and the graph show what reaches the screen with every presenter. With a
    plugin that shows the images itself (WrongGPU's HWFQ, through `RenderOverlayLayer`) the overlay runs once per
    game frame, so they showed the game's frame time there and the screen's with the host's Present; the measured
    interval is now scaled by the plugin's reported game / shown rates (a game hitch stays visible). The FPS row keeps
    "shown/game". (c) The menu's header named the API "Unknown" when only the plugin's ray reconstruction ran (no
    OptiScaler upscaler was created); it now falls back to the swap chain's API, as the FPS overlay does. The logic is
    `OptiScaler/misc/WrongGpuOverlayReadout.h`, tested by `wronggpu-edition-tests/overlay_readout_test.cpp`.
13. **Plugin interface, version 9: Frame Gen Time.** `ReportFrameGenerationTime` (appended to the table, so an older
    plugin simply never calls it) lets the FG owner report the GPU time its frame generation took per game frame: all
    the generated images of that frame and the copies that prepare them for the screen, from GPU timestamps. The FPS
    overlay gets a "Frame Gen Time" row (key `framegen`, shown from the Full overlay type on, like Upscaler Time) with
    the value and its average, and the menu footer a "Frame gen GPU time" line under the upscaler time. Without an
    external FG owner neither is shown. While the owner does not generate, has not reported for 500 ms, or reports 0,
    both read "n/a", never 0.00 ms; the average starts over each time. The logic is
    `OptiScaler/misc/WrongGpuFrameGenTime.h`, tested by `wronggpu-edition-tests/frame_gen_time_test.cpp`.

Nothing else is changed. WrongGPU itself is a separate program; it is not part of this repository.
