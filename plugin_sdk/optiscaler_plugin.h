/*
 * OptiScaler plugin API
 *
 * Lets an ASI plugin loaded by OptiScaler (plugins folder, LoadAsiPlugins=true) add its own tabs to the
 * OptiScaler menu and keep its settings in OptiScaler.ini.
 *
 * The API is plain C and does not depend on the ImGui version used by OptiScaler, so a plugin built against
 * this header keeps working with newer OptiScaler builds. No OptiScaler library or ImGui is linked.
 *
 * Usage:
 *   Export OptiPluginInit from the plugin. OptiScaler calls it once, right after InitializeASI (if present).
 *   Keep the api pointer, it stays valid for the lifetime of the process.
 *
 * Compatibility rules:
 *   - Fields are only ever appended to OptiPluginApi, never removed or reordered.
 *   - api->size is sizeof(OptiPluginApi) of the running OptiScaler. Before using a field added after
 *     version 1, check it with OPTI_API_HAS(api, Field).
 *
 * Strings are UTF-8 and copied by OptiScaler when it has to keep them.
 *
 * Threading:
 *   - Widget functions only work inside a tab draw callback, which runs on the render thread while the menu
 *     is open. Outside of it they do nothing and return false.
 *   - Draw callbacks have to be quick and must not call into D3D/Vulkan or present.
 *   - Registration, settings and logging functions can be called from any thread.
 *
 * Settings:
 *   Stored in OptiScaler.ini, in the [Plugin.<name>] section. <name> is the plugin file name without the
 *   extension and without a "-loadlate" suffix. A missing key or the value "auto" returns the default.
 *   Set* only changes the value in memory, SaveSettings (or Save INI in the menu) writes the file.
 */

#ifndef OPTISCALER_PLUGIN_H
#define OPTISCALER_PLUGIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define OPTI_PLUGIN_API_VERSION 9

    // Handle of the calling plugin, given to OptiPluginInit
    typedef struct OptiPlugin OptiPlugin;

    // Called every frame while the tab is selected and the menu is open
    typedef void (*OptiDrawTabFn)(void* userData);

    // A Streamline interposer function the plugin handles (RegisterStreamlineRoutes)
    typedef struct OptiStreamlineRoute
    {
        const char* exportName; // the function's export name in the interposer
        void* handler;          // called instead of the function, same signature
        void** next;            // receives the function to call to continue, NULL while not installed
    } OptiStreamlineRoute;

    // OptiScaler hooked a Streamline interposer module (file version major.minor.patch)
    typedef void (*OptiStreamlineHookedFn)(void* interposerModule, uint32_t major, uint32_t minor, uint32_t patch,
                                           void* userData);

    // Read access to the game's NGX parameter block for one call (RegisterNgxRayReconstruction). Keys are the
    // block's own key strings. Each getter returns false when the key is not set (the output is left unchanged).
    typedef struct OptiNgxParams
    {
        void* block; // the game's parameter block, opaque
        bool (*getResource)(void* block, const char* key, void** resource); // ID3D12Resource* (DX12)
        bool (*getPointer)(void* block, const char* key, void** value);     // plain pointer values (matrices etc.)
        bool (*getUInt)(void* block, const char* key, uint32_t* value);
        bool (*getInt)(void* block, const char* key, int32_t* value);
        bool (*getFloat)(void* block, const char* key, float* value);
    } OptiNgxParams;

    // A plugin that provides ray reconstruction to games calling NGX directly (DX12). Calls arrive on the game's
    // thread inside its NGX call; the command list is the game's own (record into it, do not close or execute it).
    typedef struct OptiNgxRayReconstruction
    {
        uint32_t size;  // sizeof(OptiNgxRayReconstruction)
        void* userData; // passed back to every function
        // The game creates the ray reconstruction feature. Return false to refuse (the game sees a failure).
        bool (*create)(void* userData, void* d3d12Device, void* commandList, const OptiNgxParams* params,
                       void** context);
        // One evaluation: read the inputs from params, record the work into commandList, write the output resource.
        bool (*evaluate)(void* userData, void* context, void* commandList, const OptiNgxParams* params);
        // The game released the feature (or OptiScaler shuts down).
        void (*release)(void* userData, void* context);
    } OptiNgxRayReconstruction;

    // Version 7: who shows the host's overlay layer (menu, sidebar, FPS overlay, notifications) to the player
    // (ReportOverlayVisibility).
    typedef enum OptiOverlayVisibility
    {
        // The host's own Present output is what the player sees, so the host draws its layer there (the default,
        // and what every plugin before version 7 gets).
        OptiOverlay_HostPresent = 0,
        // The plugin shows the images itself (the host's Present output is not shown) and composites every layer
        // RenderOverlayLayer gives it onto every image it shows. Repeat at least every 100 ms: the host treats the
        // layer as visible only while the last report is younger than 250 ms.
        OptiOverlay_Shown = 1,
        // The plugin shows the images itself and cannot show the layer (reason says why). The menu then refuses to
        // open and never blocks input.
        OptiOverlay_Hidden = 2,
    } OptiOverlayVisibility;

    // Version 7: the target RenderOverlayLayer draws into.
    typedef struct OptiOverlayLayerTarget
    {
        uint32_t size;   // sizeof(OptiOverlayLayerTarget)
        uint32_t format; // DXGI_FORMAT of texture: R8G8B8A8_UNORM, B8G8R8A8_UNORM or R16G16B16A16_FLOAT
        uint32_t width;  // texture size; the swap chain's size
        uint32_t height;
        void* hwnd;      // HWND of the game window the images are shown in
        void* texture;   // ID3D12Resource* on the game's device, render target allowed, state COMMON before and after
        void* queue;     // ID3D12CommandQueue* (direct) of the plugin on the game's device; the host executes on it
        void* fence;     // ID3D12Fence* of the plugin; the host signals fenceValue on queue after the layer
        uint64_t fenceValue; // greater than every value given before
        // Set by the host when it drew: the part of the texture that has content (pixels, right and bottom
        // exclusive); everything outside it is transparent.
        int32_t contentLeft, contentTop, contentRight, contentBottom;
    } OptiOverlayLayerTarget;

    // Version 7: ReportFrameGenerationSeverity values.
    typedef enum OptiFrameGenSeverity
    {
        OptiFrameGenSeverity_Auto = 0,     // the host decides from `generating` and the state text (version 6)
        OptiFrameGenSeverity_Ok = 1,       // green: generating as chosen
        OptiFrameGenSeverity_Warning = 2,  // amber: running, but not as chosen, or something to act on
        OptiFrameGenSeverity_Idle = 3,     // grey: off by choice, waiting, paused
        OptiFrameGenSeverity_Error = 4,    // red: broken for this session
    } OptiFrameGenSeverity;

    // Version 7: RenderOverlayLayer results.
    // Version 8: the parts of the WrongGPU page (ReportHomeStatus / RegisterHomeCard)
    typedef enum OptiHomeSlot
    {
        OptiHome_Upscaling = 0,         // a card and a status bar entry
        OptiHome_RayReconstruction = 1, // a status bar entry; while it is Ok it also names the Upscaling card's state
        OptiHome_FrameGeneration = 2,   // a card and a status bar entry
        OptiHome_Saving = 3,            // the page's footer: Ok "Saved for this game", Error "Not saved: <value>"
    } OptiHomeSlot;

    // Version 8: how Segmented draws one item
    typedef enum OptiSegmentState
    {
        OptiSegment_Normal = 0,
        OptiSegment_Running = 1,     // tagged RUNNING (the item that is in use; draw it as the current item too)
        OptiSegment_Loading = 2,     // outlined, tagged LOADING (a switch to it is in progress)
        OptiSegment_Pick = 3,        // dashed, tagged YOUR PICK (chosen, but it can't run right now)
        OptiSegment_Unavailable = 4, // greyed, not clickable, tagged NOT SET UP
    } OptiSegmentState;

    typedef enum OptiOverlayLayerResult
    {
        OptiOverlayLayer_Failed = 0, // nothing queued, fence not signalled (the host cannot draw yet, or a bad target)
        OptiOverlayLayer_Empty = 1,  // the layer has nothing to show this frame; nothing queued, fence not signalled
        OptiOverlayLayer_Drawn = 2,  // queued; the layer is complete when fence reaches fenceValue
    } OptiOverlayLayerResult;

    typedef enum OptiLogLevel
    {
        OptiLog_Debug = 0,
        OptiLog_Info = 1,
        OptiLog_Warn = 2,
        OptiLog_Error = 3,
    } OptiLogLevel;

    typedef struct OptiPluginApi
    {
        uint32_t size;    // sizeof(OptiPluginApi) of the running OptiScaler
        uint32_t version; // OPTI_PLUGIN_API_VERSION of the running OptiScaler

        // Registration -------------------------------------------------------------------------------------

        // Adds a tab under the PLUGINS group of the menu sidebar. A plugin can register several tabs.
        // description is shown as the sidebar tooltip and can be NULL.
        bool (*RegisterTab)(OptiPlugin* plugin, const char* name, const char* description, OptiDrawTabFn draw,
                            void* userData);

        // Layout, only inside a draw callback ---------------------------------------------------------------

        // Starts a new card with a title, the previous one is closed. Cards are closed after the callback.
        void (*Section)(const char* title);
        void (*Separator)(void);
        // Places the next widget on the same line as the previous one
        void (*SameLine)(void);
        void (*Spacing)(void);
        // Widgets after Disabled(true) can't be interacted with, until Disabled(false) or the end of the callback
        void (*Disabled)(bool disabled);
        // Shows a tooltip when the previous widget is hovered
        void (*ItemTooltip)(const char* text);

        // Text, only inside a draw callback -----------------------------------------------------------------

        void (*Text)(const char* text);
        void (*TextDisabled)(const char* text);
        // r, g, b, a in 0.0 - 1.0
        void (*TextColored)(float r, float g, float b, float a, const char* text);

        // Widgets, only inside a draw callback --------------------------------------------------------------
        // Labels have to be unique inside a tab. Text after "##" is not shown, "Scale##2" is drawn as "Scale".
        // format is printf-like for the value shown on the slider, NULL for the default.

        bool (*Button)(const char* label);                // true when clicked
        bool (*Checkbox)(const char* label, bool* value); // true when changed
        bool (*SliderFloat)(const char* label, float* value, float min, float max, const char* format);
        bool (*SliderInt)(const char* label, int32_t* value, int32_t min, int32_t max, const char* format);
        // items is an array of itemCount strings, current is the selected index
        bool (*Combo)(const char* label, int32_t* current, const char* const* items, int32_t itemCount);
        // buffer is a zero terminated UTF-8 string that is edited in place
        bool (*InputText)(const char* label, char* buffer, size_t bufferSize);
        // rgba is float[4] in 0.0 - 1.0
        bool (*ColorEdit)(const char* label, float* rgba, bool withAlpha);

        // Menu state ----------------------------------------------------------------------------------------

        // UI scale of the menu, multiply custom sizes by it
        float (*GetMenuScale)(void);
        bool (*IsMenuOpen)(void);

        // Settings in [Plugin.<name>] of OptiScaler.ini ---------------------------------------------------

        bool (*GetBool)(OptiPlugin* plugin, const char* key, bool defaultValue);
        int32_t (*GetInt)(OptiPlugin* plugin, const char* key, int32_t defaultValue);
        float (*GetFloat)(OptiPlugin* plugin, const char* key, float defaultValue);
        // Copies the value to buffer (always zero terminated, truncated if needed).
        // Returns false and copies defaultValue when the key is missing.
        bool (*GetString)(OptiPlugin* plugin, const char* key, char* buffer, size_t bufferSize,
                          const char* defaultValue);

        void (*SetBool)(OptiPlugin* plugin, const char* key, bool value);
        void (*SetInt)(OptiPlugin* plugin, const char* key, int32_t value);
        void (*SetFloat)(OptiPlugin* plugin, const char* key, float value);
        void (*SetString)(OptiPlugin* plugin, const char* key, const char* value);
        // Removes the key, Get* returns the default afterwards
        void (*ResetValue)(OptiPlugin* plugin, const char* key);

        // Writes OptiScaler.ini to the disk
        bool (*SaveSettings)(OptiPlugin* plugin);

        // Misc ------------------------------------------------------------------------------------------------

        // Writes to the OptiScaler log, prefixed with the plugin name
        void (*Log)(OptiPlugin* plugin, OptiLogLevel level, const char* message);

        // Version 2 -------------------------------------------------------------------------------------------

        // Adds a card at the top of the Custom tab (the tab the menu opens on), shown whatever state the
        // upscaler is in. The callback draws the card's content, OptiScaler draws the card with its title.
        bool (*RegisterCustomCard)(OptiPlugin* plugin, const char* title, OptiDrawTabFn draw, void* userData);
        // An upscaler the plugin runs itself, outside of OptiScaler's upscalers (ray reconstruction for example):
        // its name and the GPU time of its last frame in ms. Shown in the FPS overlay and the menu while none of
        // OptiScaler's own upscalers is in use. Call it once per frame from any thread; a name that isn't reported
        // for half a second is no longer shown.
        void (*ReportUpscaler)(OptiPlugin* plugin, const char* name, float gpuTimeMs);

        // Version 3 -------------------------------------------------------------------------------------------

        // Streamline functions a plugin handles itself (a plugin that provides a Streamline feature, ray
        // reconstruction for example). Each route names a function of the game's Streamline 2.x interposer by its
        // export name; OptiScaler installs the plugin's handler in front of that function right after it hooks the
        // interposer (at once when the interposer is already hooked) and stores in *next the
        // function to call to continue (OptiScaler's own handling, if any, then Streamline). *next is NULL while
        // the route is not installed. The routes are removed when OptiScaler unhooks the interposer and installed
        // again on the next one. The route array is copied; next must stay valid for the lifetime of the process.
        // Returns false if a route is invalid (nothing is kept) or the plugin already registered routes.
        bool (*RegisterStreamlineRoutes)(OptiPlugin* plugin, const OptiStreamlineRoute* routes, uint32_t count);
        // Called each time OptiScaler hooked a Streamline 2.x interposer (module handle and its file version), before
        // the routes are installed, and at once if one is already hooked. A plugin that supports only some
        // Streamline versions registers its routes from this callback.
        bool (*SetStreamlineCallback)(OptiPlugin* plugin, OptiStreamlineHookedFn hooked, void* userData);

        // Version 4 -------------------------------------------------------------------------------------------

        // Ray reconstruction for games that call NGX directly (Unreal Engine's DLSS plugin, Nixxes ports): while a
        // provider is registered, OptiScaler reports ray reconstruction as available in the capability parameters and
        // sends the DX12 ray reconstruction feature's create / evaluate / release to it instead of its own handling.
        // The structure is copied. One provider per process; returns false if one is already registered.
        bool (*RegisterNgxRayReconstruction)(OptiPlugin* plugin, const OptiNgxRayReconstruction* provider);

        // Version 5 -------------------------------------------------------------------------------------------

        // Work a plugin records into the game's own command list outside of OptiScaler's upscaler calls (a feature
        // it runs from a Streamline route, for example). Call Begin before the first command and End after the last
        // one, on the game's thread, always as a pair. In between OptiScaler does not record the list's bound state
        // as the game's; End puts back the game's root signatures (RestoreComputeSignature /
        // RestoreGraphicSignature) and, with ExtendedStateRestore, also its root arguments, descriptor heaps and
        // pipeline state, as the game last bound them. Games that do not rebind their state after such a call then
        // keep working. commandList is the native ID3D12GraphicsCommandList*. Pairs may nest; only the outermost
        // pair restores.
        void (*BeginExternalCommandListWork)(OptiPlugin* plugin, void* commandList);
        void (*EndExternalCommandListWork)(OptiPlugin* plugin, void* commandList);

        // Version 6 -------------------------------------------------------------------------------------------

        // Claims the host's FG output for this plugin. Repeat to update the status and output/base display rates
        // (frames/second, 0 if unknown). Passing a null or empty name releases the plugin's claim and clears its
        // report. Strings are copied; state is the short sidebar label, text is the detailed status, input is the
        // game's FG interface name (may be null). Returns false if the output is owned by another plugin, native FG
        // already reserved it, or swap-chain creation already began. A plugin must obtain the claim before installing
        // FG hooks. Ownership lasts until the plugin releases it or the process exits (the host also releases it if
        // OptiPluginInit fails or returns false). Active status and rates expire if updates stop. Call from any thread.
        bool (*ReportFrameGeneration)(OptiPlugin* plugin, const char* name, const char* state, const char* text,
                                      const char* input, float displayedFps, float baseFps, bool generating);

        // Draws with the usual plugin widgets below the input/output rows of the Frame Gen tab, whether or not the
        // plugin owns the FG output. One callback per plugin. The callback draws its content inside the host card.
        bool (*RegisterFrameGenSection)(OptiPlugin* plugin, OptiDrawTabFn draw, void* userData);

        // Version 7 -------------------------------------------------------------------------------------------

        // For a plugin that owns the FG output and shows the images itself (a presenter that does not present the
        // host's swap chain, so the host's Present never runs or is never seen). Call once per game frame, on the
        // thread that presents the game's frames, instead of the host's Present. The host runs its overlay frame
        // (menu key and menu input, FPS overlay, notifications) and, when there is something to show, draws the
        // layer into target->texture: cleared to transparent, premultiplied alpha, in the colour encoding of the swap
        // chain (gamma SDR, HDR10 PQ or linear scRGB, as the host draws onto the swap chain), on its own command list,
        // executed on target->queue, then signals target->fence with target->fenceValue. Composite it with
        // out = layer.rgb + image.rgb * (1 - layer.a) onto every image shown (real and generated), never onto
        // frame generation's inputs. Returns an OptiOverlayLayerResult. Only the plugin that owns the FG output.
        int32_t (*RenderOverlayLayer)(OptiPlugin* plugin, OptiOverlayLayerTarget* target);

        // Who shows the host's overlay layer (OptiOverlayVisibility; reason may be null, copied). Only the plugin
        // that owns the FG output; any thread. The menu opens and captures input only while the layer is visible:
        // HostPresent, or Shown younger than 250 ms. Hidden or stale: the menu refuses to open (an open menu
        // closes), input is never blocked, and the host logs why. Released with the FG output.
        void (*ReportOverlayVisibility)(OptiPlugin* plugin, uint32_t visibility, const char* reason);

        // Version 7: how the sidebar colours the FG owner's row (OptiFrameGenSeverity), so the colour never depends on
        // the state text. Kept until the plugin reports another one or a new report goes stale; false when the plugin
        // does not own the FG output or the value is unknown.
        bool (*ReportFrameGenerationSeverity)(OptiPlugin* plugin, uint32_t severity);

        // Version 8 -------------------------------------------------------------------------------------------
        // The WrongGPU page: the first entry of the sidebar while any plugin registered a home card. A status bar on
        // top (one entry per slot, worst state first), then two cards, Upscaling and Frame generation, each with an
        // Advanced drawer. The page replaces Save Settings with "Saved for this game" (OptiHome_Saving).

        // Draws into the card of `card` (OptiHome_Upscaling or OptiHome_FrameGeneration), ordered by `order` (lowest
        // first) when several plugins share a card. drawAdvanced (may be NULL) draws inside the card's Advanced
        // drawer. Called while the page is shown. One registration per plugin and card; false otherwise.
        bool (*RegisterHomeCard)(OptiPlugin* plugin, uint32_t card, int32_t order, OptiDrawTabFn draw,
                                 OptiDrawTabFn drawAdvanced, void* userData);
        // The state of `slot` (OptiHomeSlot): word is the short state ("Working", "Stopped"), value the short fact
        // ("Model M Fast", "4x"), severity an OptiFrameGenSeverity (Ok, Warning, Idle, Error). Strings are copied. A
        // report older than 2 s no longer shows (OptiHome_Saving never expires). Any thread.
        void (*ReportHomeStatus)(OptiPlugin* plugin, uint32_t slot, const char* word, const char* value,
                                 uint32_t severity);

        // Widgets for home cards (any draw callback, like the other widgets).
        // A row of buttons; states (may be NULL) holds one OptiSegmentState per item. Returns true when the player
        // clicked an item other than *current, which is then set to it. Unavailable items can't be clicked.
        bool (*Segmented)(const char* id, int32_t* current, const char* const* items, const uint32_t* states,
                          int32_t itemCount);
        bool (*Toggle)(const char* label, bool* value); // a switch, true when changed
        bool (*PrimaryButton)(const char* label);       // the one action of a card, true when clicked
        void (*Badge)(const char* text, uint32_t severity);
        // Text larger than the body text (scale 1.0 to 3.0), then note (may be NULL) in body text on its baseline
        void (*Heading)(const char* text, float scale, const char* note);
        // A looping bar for work with no known end
        void (*ProgressIndeterminate)(const char* id);
        // A value the player can't change here (a padlock, the value, then the note)
        void (*LockedValue)(const char* value, const char* note);
        // One numbered step of a fix ("1", then the text)
        void (*Step)(int32_t number, const char* text);

        // The custom upscaler's version list (the version box of the Upscaling tab), by a version's name without
        // the hidden "##" part ("WrongGPU Model K"): -1 not listed, 0 listed, 1 the stored entry. These two only work
        // inside a draw callback (the render thread, where the menu changes the upscaler).
        int32_t (*UpscalerEntry)(OptiPlugin* plugin, const char* name);
        // Selects that entry. playerPick: as if the player picked it in the version box (its upscaler is told first,
        // then it is recreated); false: only the stored entry changes, so the box shows what runs (no call, no
        // recreate). False when the entry is not listed or the upscaler refused the pick.
        bool (*SelectUpscalerEntry)(OptiPlugin* plugin, const char* name, bool playerPick);

        // Version 9 -------------------------------------------------------------------------------------------

        // The GPU time the FG owner's frame generation took per game frame, in ms: every timed piece of its GPU work
        // for one game frame (all the generated images of that frame and the copies that prepare them for the
        // screen), measured with GPU timestamps and summed over the queues it ran on. generatedImages: generated
        // images per game frame (0 if unknown). Shown as "Frame Gen Time" in the FPS overlay and the menu while the
        // plugin's FG generates. 0 (or a report older than 500 ms, or a plugin that never calls this) shows "n/a".
        // Only the plugin that owns the FG output; any thread; at most a few times per second is enough.
        void (*ReportFrameGenerationTime)(OptiPlugin* plugin, float gpuTimeMs, uint32_t generatedImages);

    } OptiPluginApi;

// True when the running OptiScaler has the given field of OptiPluginApi
#define OPTI_API_HAS(api, field)                                                                                       \
    ((api) != NULL && (api)->size >= offsetof(OptiPluginApi, field) + sizeof((api)->field) && (api)->field != NULL)

    // Exported by the plugin. Return false to not use the API (nothing registered is kept).
    typedef bool (*PFN_OptiPluginInit)(const OptiPluginApi* api, OptiPlugin* plugin);

#define OPTI_PLUGIN_INIT_NAME "OptiPluginInit"

    // Optional v6 export. The host calls this before InitializeASI so a plugin can defer hook installation until
    // OptiPluginInit provides the API and it can claim exclusive ownership. Do not install hooks in this callback.
    typedef void (*PFN_OptiPluginPrepareASI)(void);
#define OPTI_PLUGIN_PREPARE_ASI_NAME "OptiPluginPrepareASI"

#ifdef __cplusplus
}
#endif

#endif // OPTISCALER_PLUGIN_H
