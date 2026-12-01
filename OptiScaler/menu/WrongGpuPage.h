#pragma once

// WrongGPU edition, plugin interface 8: the WrongGPU page's drawing and its widgets (plugin_sdk/optiscaler_plugin.h,
// RegisterHomeCard / ReportHomeStatus / Segmented ... Step). Only ImGui and misc/WrongGpuHomePage.h, so the page can
// also be drawn outside of a game (wronggpu-edition-tests/page_render). PluginApi keeps the registry, the reports and
// the crash guard around plugin code; the page asks it for each card's content through CardSource.

#include <imgui/imgui.h>

#include "../misc/WrongGpuHomePage.h"

#include <cstdint>
#include <string>

namespace wronggpu_page
{

using ColorMapFn = ImVec4 (*)(const ImVec4&);

// What every widget needs: the menu scale, the menu's colour map (HDR) and whether widgets are disabled right now
struct Ctx
{
    float scale = 1.0f;
    ColorMapFn map = nullptr;
    bool disabled = false;
};

bool Segmented(const Ctx& ctx, const char* id, int32_t* current, const char* const* items, const uint32_t* states,
               int32_t count);
bool Toggle(const Ctx& ctx, const char* label, bool* value);
bool PrimaryButton(const Ctx& ctx, const char* label);
void Badge(const Ctx& ctx, const char* text, uint32_t severity, float textScale = 0.8f);
void Heading(const Ctx& ctx, const char* text, float scale, const char* note);
void ProgressIndeterminate(const Ctx& ctx);
void LockedValue(const Ctx& ctx, const char* value, const char* note);
void Step(const Ctx& ctx, int32_t number, const char* text);

// The plugins' content of a card (OptiHome_Upscaling or OptiHome_FrameGeneration), drawn by whoever holds the
// registry (PluginApi draws each callback inside its crash guard)
struct CardSource
{
    bool (*hasContent)(uint32_t card, void* user) = nullptr;
    bool (*hasAdvanced)(uint32_t card, void* user) = nullptr;
    void (*draw)(uint32_t card, bool advanced, void* user) = nullptr;
    void* user = nullptr;
};

struct PageOptions
{
    bool openAdvanced = false; // an offline render opens the drawers once
};

// The status bar, then the Upscaling and Frame generation cards (side by side when they fit)
void DrawPage(const Ctx& ctx, const wronggpu_home::View& view, const CardSource& cards, const PageOptions& options = {});

// The page's worst state as a dot (the sidebar entry): a ring while idle
void DrawStateDot(const Ctx& ctx, ImVec2 center, uint32_t severity);

// The footer's "Saved for this game" (or "Not saved: ...") and its width
float SaveStateWidth(const Ctx& ctx, const wronggpu_home::View& view);
void DrawSaveState(const Ctx& ctx, const wronggpu_home::View& view);

// A sidebar status row (the SR or FG value) that fits the rest of its line: the longest of
// wronggpu_home::SidebarForms that fits, else the last one cut with "...". Hovering a shortened row shows the full
// text, then `tooltip` when given; an unshortened row shows `tooltip` alone.
void SidebarRow(const ImVec4& color, const std::string& full, const std::string& pageValue = {},
                const char* tooltip = nullptr);

} // namespace wronggpu_page
