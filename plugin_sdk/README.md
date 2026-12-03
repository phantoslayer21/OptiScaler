# OptiScaler plugin SDK

ASI plugins loaded by OptiScaler can add their own tabs to the OptiScaler menu and keep their settings in `OptiScaler.ini`.

- The API is a plain C function table defined in [`optiscaler_plugin.h`](optiscaler_plugin.h). This header is all you need: you don't link against OptiScaler or ImGui.
- Plugins don't have to be rebuilt for newer OptiScaler versions. Fields are only ever appended to `OptiPluginApi`, so before you use a field added after version 1, check it with `OPTI_API_HAS(api, Field)`.

## Getting started

1. Export `OptiPluginInit` from your plugin:

   ```cpp
   extern "C" __declspec(dllexport) bool OptiPluginInit(const OptiPluginApi* api, OptiPlugin* plugin)
   {
       api->RegisterTab(plugin, "My Plugin", "Tooltip in the sidebar", DrawTab, nullptr);
       return true;
   }
   ```

   OptiScaler calls it once, right after `InitializeASI`. Return `false` to opt out; any tabs you registered are then removed.
2. Put the `.asi` file in the `plugins` folder and set `LoadAsiPlugins=true` in `OptiScaler.ini`.
3. Your tabs appear under **PLUGINS** in the menu sidebar.

## Drawing

Inside a draw callback you can use `Section`, `Text`, `Checkbox`, `SliderFloat`/`SliderInt`, `Combo`, `InputText`, `ColorEdit`, `Button`, `SameLine`, `Disabled` and `ItemTooltip`.

- `Section` starts a card like the ones in OptiScaler's own tabs.
- Cards, disabled blocks and IDs are closed by OptiScaler after the callback, so a plugin can't leave ImGui in a broken state.
- Widget functions do nothing when called outside a draw callback or from another thread.
- Draw callbacks run on the render thread while the menu is open. Keep them fast, don't call D3D/Vulkan from them, and protect any data you share with your own threads.
- If a callback crashes, OptiScaler disables that tab and logs it, instead of crashing the game.

## Settings

Settings are stored in the `[Plugin.<name>]` section of `OptiScaler.ini`, where `<name>` is the plugin file name without the extension and without a `-loadlate` suffix.

- `Get*` returns the default when the key is missing or set to `auto`.
- `Set*` only changes the value in memory. `SaveSettings`, or **Save INI** in the menu, writes the file.
- `ResetValue` removes the key.

## Overlay layer (version 7)

A plugin that owns the FG output and shows the images itself (it never presents the swap chain OptiScaler wraps) can still show OptiScaler's menu, sidebar, FPS overlay and notifications:

- Once per game frame, on the thread that presents the game's frames, call `RenderOverlayLayer` with an `OptiOverlayLayerTarget`: your D3D12 texture (`R8G8B8A8_UNORM`, `B8G8R8A8_UNORM` or `R16G16B16A16_FLOAT`, swap-chain size, render target allowed, state `COMMON`), your direct queue, your fence and the next fence value. OptiScaler runs its overlay frame (the menu key and menu input are handled there) and, when there is something to show, draws it cleared to transparent with premultiplied alpha, in the swap chain's colour encoding, and returns `OptiOverlayLayer_Drawn` with the drawn rectangle; `OptiOverlayLayer_Empty` means there is nothing to show.
- Composite the newest completed layer onto every image you show with `out = layer.rgb + image.rgb * (1 - layer.a)`, after the image is produced and before it is presented. Never composite onto frame generation's inputs, and never wait for a layer that has not completed: use the previous one.
- Report who shows the layer with `ReportOverlayVisibility`: `OptiOverlay_Shown` at least every 100 ms while you composite it, `OptiOverlay_Hidden` with a reason when you cannot, `OptiOverlay_HostPresent` when OptiScaler's own Present is shown again. The menu opens and blocks input only while the layer is visible.

## WrongGPU page (version 8)

A page of its own, first in the sidebar, for a plugin set that runs the game's upscaling and frame generation:

- `RegisterHomeCard(plugin, OptiHome_Upscaling or OptiHome_FrameGeneration, order, draw, drawAdvanced, userData)` puts your content into that card (lowest `order` first when several plugins share it) and, with `drawAdvanced`, into the card's Advanced drawer. Draw only what the player needs; keep everything else in Advanced.
- `ReportHomeStatus(plugin, slot, word, value, severity)` from your draw callback (or any thread) fills the status bar and the card's chip: `word` is the short state ("Working", "Stopped"), `value` the short fact ("Model M Fast", "4x"), `severity` an `OptiFrameGenSeverity`. Report `OptiHome_Saving` after each save: Ok, or Error with why, which the footer shows instead of "Saved for this game".
- Widgets made for the cards: `Segmented` (a row of buttons; give each item an `OptiSegmentState` to mark the item in use, a switch in progress, a choice that can't run, or one that isn't available), `Toggle`, `PrimaryButton` (a card's one action), `Badge`, `Heading` (large text with a note on its baseline), `ProgressIndeterminate`, `LockedValue` (a value set elsewhere, with a note saying where) and `Step` (numbered fix steps).
- `UpscalerEntry` / `SelectUpscalerEntry` reach the custom upscaler's version box by entry name, inside a draw callback.

## Frame generation GPU time (version 9)

- The plugin that owns the FG output calls `ReportFrameGenerationTime(plugin, gpuTimeMs, generatedImages)` a few times per second while it generates: the GPU time its frame generation took per game frame (all the generated images of that frame and the copies that prepare them for the screen), from GPU timestamps, read without waiting. OptiScaler shows it as "Frame Gen Time" (current and average) in the FPS overlay and under the upscaler time in the menu footer.
- 0, a report older than 500 ms, or a plugin that never calls the function shows "n/a"; without an external FG owner the readout is not shown. Check for the field with `OPTI_API_HAS(api, ReportFrameGenerationTime)` so an older OptiScaler is fine.

## Sample

[`sample/`](sample) contains a plugin that uses every function of the API.

To build it:

1. Install Visual Studio 2022 or newer with the **Desktop development with C++** workload. The free Community edition is enough.
2. Open `sample/SamplePlugin.vcxproj` in Visual Studio (File → Open → Project/Solution).
3. Select the `Release` configuration and the `x64` platform in the toolbar.
4. Build → Build Solution.

The plugin is written to `sample/bin/Release/SamplePlugin.asi`. Copy it to the `plugins` folder next to OptiScaler and set `LoadAsiPlugins=true` in `OptiScaler.ini`.
