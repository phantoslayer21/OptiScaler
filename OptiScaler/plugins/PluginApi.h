#pragma once

#include "SysUtils.h"
#include "ExternalFrameGeneration.h"

#include "../../plugin_sdk/optiscaler_plugin.h"
#include "../misc/WrongGpuOverlayLayer.h"
#include "../misc/WrongGpuFrameGenTime.h"

#include <imgui/imgui.h>

// OptiScaler side of plugin_sdk/optiscaler_plugin.h
class PluginApi
{
  public:
    struct TabInfo
    {
        std::string name;
        std::string description;
    };

    // Calls OptiPluginInit of a loaded ASI plugin, once per module
    static void InitPlugin(HMODULE module, PFN_OptiPluginInit init, const std::filesystem::path& path);

    static std::vector<TabInfo> GetTabs();

    // Draws a registered tab inside of the menu, colorMap adjusts colors for the HDR menu
    static void DrawTab(size_t index, float menuScale, ImVec4 (*colorMap)(const ImVec4&));

    // Draws the cards plugins added to the Custom tab, returns false when there are none
    static bool DrawCustomCards(float menuScale, ImVec4 (*colorMap)(const ImVec4&));

    // The upscaler a plugin reported in the last half second (ReportUpscaler), false when there is none
    static bool ReportedUpscaler(std::string* name, float* gpuTimeMs);

    using FrameGenerationReport = ExternalFrameGenerationReport;

    static FrameGenerationReport ReportedFrameGeneration();
    // Plugin interface 9: the FG owner's GPU time per game frame (ReportFrameGenerationTime): hidden without an
    // external FG owner, "n/a" while it does not generate or has no fresh report
    static WrongGpuFrameGenTime::Shown ReportedFrameGenerationTime();
    static ExternalFrameGenerationActivity ExternalFrameGeneration();
    static bool HasExternalFrameGeneration();
    // Plugin interface 7: whether the overlay layer (menu, sidebar, FPS overlay) is visible to the player; the menu
    // opens and captures input only while it is. Called once per overlay frame (the menu's render tick; layerFrame: it
    // runs in the plugin's RenderOverlayLayer), which it counts for the Shown confirmation rule.
    // ShouldLogOverlayRefusal rate-limits the refusal line.
    static WrongGpuOverlay::Decision OverlayLayerVisibility(bool layerFrame);
    static bool ShouldLogOverlayRefusal(const std::string& reason);
    static void NoteSwapChainCreation();
    // Native FG keeps its reservation for the process because its swapchain can be recreated.
    static bool ReserveNativeFrameGeneration();
    static void DrawFrameGenSections(float menuScale, ImVec4 (*colorMap)(const ImVec4&));

    // Plugin interface 8: the WrongGPU page (RegisterHomeCard / ReportHomeStatus). HasHomePage: a plugin registered a
    // card. DrawHomePage: the status bar and the two cards. DrawHomeStateDot: the page's worst state as a dot (the
    // sidebar). HomeSaveStateWidth / DrawHomeSaveState: "Saved for this game" (or "Not saved: ...") for the footer.
    static bool HasHomePage();
    static void DrawHomePage(float menuScale, ImVec4 (*colorMap)(const ImVec4&));
    static void DrawHomeStateDot(ImVec2 center, float menuScale, ImVec4 (*colorMap)(const ImVec4&));
    static float HomeSaveStateWidth(float menuScale);
    static void DrawHomeSaveState(float menuScale, ImVec4 (*colorMap)(const ImVec4&));
    // The sidebar's SR / FG value shortened to fit its line ("SR  M Fast", "FG  4x Precise"); a shortened row shows
    // the full text on hover, then `tooltip`
    static void DrawSidebarRow(const ImVec4& color, const std::string& full, bool upscalerRow, const char* tooltip);

    // Called by StreamlineHooks: installs the plugins' Streamline routes on the interposer it just hooked (2.x),
    // and removes them before it unhooks the interposer
    static void OnInterposerHooked(HMODULE module, uint32_t major, uint32_t minor, uint32_t patch);
    static void OnInterposerUnhooking();

    // The ray reconstruction provider a plugin registered for NGX-direct games (version 4), nullptr when none
    static const OptiNgxRayReconstruction* NgxRayReconstruction();

    // Brackets work a plugin records into the game's command list (version 5); also used around the NGX ray
    // reconstruction provider's evaluate. plugin can be nullptr.
    static void BeginCommandListWork(OptiPlugin* plugin, void* commandList);
    static void EndCommandListWork(OptiPlugin* plugin, void* commandList);
};
