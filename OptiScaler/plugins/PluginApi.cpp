#include "pch.h"

#include "PluginApi.h"

#include "Config.h"
#include "menu/menu_common.h"
#include "menu/menu_overlay_dx.h"
#include "misc/WrongGpuOverlayLayer.h"
#include "misc/WrongGpuHomePage.h"
#include "menu/WrongGpuPage.h"

#include <imgui/imgui_internal.h>

#include <charconv>
#include <limits>

#include <proxies/KernelBase_Proxy.h>
#include "detours/detours.h"
#include <hooks/D3D12_Hooks.h>

struct OptiPlugin
{
    std::string name;
    std::string section; // Plugin.<name> in OptiScaler.ini
};

namespace
{
struct PluginTab
{
    OptiPlugin* plugin;
    std::string name;
    std::string description;
    OptiDrawTabFn draw;
    void* userData;
    bool faulted = false;
};

// Plugins live as long as the process, the API keeps pointers to them
std::vector<std::unique_ptr<OptiPlugin>> _plugins;
std::vector<HMODULE> _initedModules;
std::vector<std::shared_ptr<PluginTab>> _tabs;
std::vector<std::shared_ptr<PluginTab>> _cards; // Custom tab cards, name is the card title
std::vector<std::shared_ptr<PluginTab>> _frameGenSections;

// Plugin interface 8: the WrongGPU page's cards (under _mutex) and the state its plugins report (under _homeMutex)
struct HomeCard
{
    OptiPlugin* plugin = nullptr;
    uint32_t card = 0;
    int32_t order = 0;
    std::shared_ptr<PluginTab> main;
    std::shared_ptr<PluginTab> advanced; // null without an Advanced callback
};
std::vector<HomeCard> _homeCards; // by card, then order
wronggpu_home::Board _homeBoard;
std::mutex _homeMutex;
std::mutex _mutex;

ExternalFrameGenerationState _frameGenState;

// Plugin interface 7: is the overlay layer visible to the player (misc/WrongGpuOverlayLayer.h)
WrongGpuOverlay::Gate _overlayGate;
WrongGpuOverlay::RefusalLog _overlayRefusalLog;
uint32_t _overlayLoggedVisibility = 0xFFFFFFFFu;
std::mutex _overlayMutex;

// The upscaler a plugin runs itself (ReportUpscaler)
struct ReportedUpscalerState
{
    std::string name;
    float gpuTimeMs = 0.0f;
    ULONGLONG at = 0; // GetTickCount64 of the last report
};
ReportedUpscalerState _reported;
std::mutex _reportedMutex;

// Plugin interface 9: the FG owner's GPU time per game frame (ReportFrameGenerationTime)
WrongGpuFrameGenTime::Report _frameGenTime;
std::mutex _frameGenTimeMutex;

// Streamline functions plugins handle themselves (RegisterStreamlineRoutes)
struct StreamlineRoute
{
    std::string exportName;
    void* handler = nullptr;
    void** next = nullptr;
    bool installed = false;
};

struct PluginStreamlineRoutes
{
    OptiPlugin* plugin = nullptr;
    std::vector<StreamlineRoute> routes;
    OptiStreamlineHookedFn hooked = nullptr;
    void* hookedUserData = nullptr;
};

std::vector<PluginStreamlineRoutes> _slRoutes;
std::recursive_mutex _slMutex;
HMODULE _slModule = nullptr; // interposer the routes are installed on, null while none is hooked
uint32_t _slVersion[3] = {};

// State of the draw callback that is running, widgets do nothing without it
struct TabDrawState
{
    std::optional<ScopedCard> card;
    bool disabled = false;
    ImVec4 (*colorMap)(const ImVec4&) = nullptr;
};

thread_local TabDrawState* _draw = nullptr;
float _menuScale = 1.0f;

// Plugin code is called through these, a crash in it disables the plugin instead of the game
bool CallDraw(OptiDrawTabFn draw, void* userData)
{
    __try
    {
        draw(userData);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool CallInit(PFN_OptiPluginInit init, const OptiPluginApi* api, OptiPlugin* plugin, bool* result)
{
    __try
    {
        *result = init(api, plugin);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

void ShowItemTooltip(const char* text)
{
    if (text == nullptr || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        return;

    ImGui::BeginTooltip();
    ImGui::TextUnformatted(text);
    ImGui::EndTooltip();
}

void WrappedText(const char* text, const ImVec4* color)
{
    if (color != nullptr)
        ImGui::PushStyleColor(ImGuiCol_Text, _draw->colorMap != nullptr ? _draw->colorMap(*color) : *color);

    ImGui::TextWrapped("%s", text);

    if (color != nullptr)
        ImGui::PopStyleColor();
}

// Copies at most bufferSize - 1 bytes without cutting a UTF-8 character in half
void CopyUtf8(const std::string& value, char* buffer, size_t bufferSize)
{
    if (buffer == nullptr || bufferSize == 0)
        return;

    size_t length = std::min(value.size(), bufferSize - 1);

    // Continuation bytes are 10xxxxxx
    if (length < value.size())
    {
        while (length > 0 && (static_cast<unsigned char>(value[length]) & 0xC0) == 0x80)
            length--;
    }

    memcpy(buffer, value.data(), length);
    buffer[length] = '\0';
}

// "auto" is treated as a missing value, like for OptiScaler options
std::optional<std::string> ReadValue(OptiPlugin* plugin, const char* key)
{
    if (plugin == nullptr || key == nullptr)
        return std::nullopt;

    auto value = Config::Instance()->GetRawValue(plugin->section.c_str(), key);
    if (!value.has_value())
        return std::nullopt;

    std::string lower = *value;
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return (char) std::tolower(c); });

    if (lower == "auto")
        return std::nullopt;

    return value;
}

template <typename T> std::optional<T> ParseNumber(const std::string& text)
{
    T value {};
    const char* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(text.data(), end, value);

    if (ec != std::errc() || ptr != end)
        return std::nullopt;

    return value;
}

void WriteValue(OptiPlugin* plugin, const char* key, const std::string& value)
{
    if (plugin == nullptr || key == nullptr)
        return;

    Config::Instance()->SetRawValue(plugin->section.c_str(), key, value.c_str());
}

// API functions -----------------------------

bool Api_RegisterTab(OptiPlugin* plugin, const char* name, const char* description, OptiDrawTabFn draw, void* userData)
{
    if (plugin == nullptr || name == nullptr || name[0] == '\0' || draw == nullptr)
        return false;

    auto tab = std::make_shared<PluginTab>();
    tab->plugin = plugin;
    tab->name = name;
    tab->description = description != nullptr ? description : "";
    tab->draw = draw;
    tab->userData = userData;

    std::lock_guard<std::mutex> lock(_mutex);
    _tabs.push_back(std::move(tab));

    LOG_INFO("[{}] Registered tab: {}", plugin->name, name);

    return true;
}

bool Api_RegisterCustomCard(OptiPlugin* plugin, const char* title, OptiDrawTabFn draw, void* userData)
{
    if (plugin == nullptr || title == nullptr || title[0] == '\0' || draw == nullptr)
        return false;

    auto card = std::make_shared<PluginTab>();
    card->plugin = plugin;
    card->name = title;
    card->draw = draw;
    card->userData = userData;

    std::lock_guard<std::mutex> lock(_mutex);
    _cards.push_back(std::move(card));

    LOG_INFO("[{}] Registered Custom tab card: {}", plugin->name, title);

    return true;
}

bool Api_RegisterFrameGenSection(OptiPlugin* plugin, OptiDrawTabFn draw, void* userData)
{
    if (plugin == nullptr || draw == nullptr)
        return false;

    std::lock_guard<std::mutex> lock(_mutex);
    const auto found = std::ranges::find_if(_frameGenSections, [plugin](const auto& entry) {
        return entry->plugin == plugin;
    });
    if (found != _frameGenSections.end())
        return (*found)->draw == draw && (*found)->userData == userData;

    auto section = std::make_shared<PluginTab>();
    section->plugin = plugin;
    section->name = "Frame Gen";
    section->draw = draw;
    section->userData = userData;
    _frameGenSections.push_back(std::move(section));
    return true;
}

bool Api_ReportFrameGeneration(OptiPlugin* plugin, const char* name, const char* state, const char* text,
                               const char* input, float displayedFps, float baseFps, bool generating)
{
    if (plugin == nullptr)
        return false;

    const auto claim =
        _frameGenState.Report(plugin, name, state, text, input, displayedFps, baseFps, generating, GetTickCount64());
    if (claim == ExternalFrameGenerationOwner::ClaimResult::SwapChainStarted)
        LOG_WARN("[{}] External FG claim declined because swap-chain creation has already started", plugin->name);

    // Plugin interface 7: the overlay gate follows the owner's reports (a plugin before 7 only sends these)
    if (claim == ExternalFrameGenerationOwner::ClaimResult::Accepted)
    {
        std::lock_guard<std::mutex> lock(_overlayMutex);
        if (name == nullptr || *name == '\0')
        {
            _overlayGate.Reset();
            _overlayLoggedVisibility = 0xFFFFFFFFu;
        }
        else
        {
            _overlayGate.NoteFrameGenerationReport(generating, state != nullptr ? state : "",
                                                   text != nullptr ? text : "");
        }
    }

    return claim == ExternalFrameGenerationOwner::ClaimResult::Accepted;
}

int32_t Api_RenderOverlayLayer(OptiPlugin* plugin, OptiOverlayLayerTarget* target)
{
    if (plugin == nullptr || target == nullptr || target->size < sizeof(OptiOverlayLayerTarget) ||
        !_frameGenState.IsOwner(plugin))
    {
        return OptiOverlayLayer_Failed;
    }

    try
    {
        return MenuOverlayDx::RenderLayer(*target);
    }
    catch (...)
    {
        LOG_ERROR("[{}] Overlay layer failed", plugin->name);
        return OptiOverlayLayer_Failed;
    }
}

bool Api_ReportFrameGenerationSeverity(OptiPlugin* plugin, uint32_t severity)
{
    return plugin != nullptr && _frameGenState.SetSeverity(plugin, severity);
}

void Api_ReportOverlayVisibility(OptiPlugin* plugin, uint32_t visibility, const char* reason)
{
    if (plugin == nullptr || !_frameGenState.IsOwner(plugin))
        return;

    std::lock_guard<std::mutex> lock(_overlayMutex);
    _overlayGate.Report(visibility, reason, GetTickCount64());

    // One line per change of state (Shown is repeated every frame)
    if (visibility != _overlayLoggedVisibility)
    {
        _overlayLoggedVisibility = visibility;
        switch (visibility)
        {
        case OptiOverlay_HostPresent:
            LOG_INFO("[{}] overlay layer: shown through OptiScaler's Present", plugin->name);
            break;
        case OptiOverlay_Shown:
            LOG_INFO("[{}] overlay layer: shown by the plugin's presenter", plugin->name);
            break;
        default:
            LOG_WARN("[{}] overlay layer: not visible ({})", plugin->name,
                     reason != nullptr && *reason != '\0' ? reason : "no reason given");
            break;
        }
    }
}

void Api_ReportFrameGenerationTime(OptiPlugin* plugin, float gpuTimeMs, uint32_t generatedImages)
{
    if (plugin == nullptr || !_frameGenState.IsOwner(plugin))
        return;

    std::lock_guard<std::mutex> lock(_frameGenTimeMutex);
    _frameGenTime = WrongGpuFrameGenTime::Report::Make(gpuTimeMs, generatedImages, GetTickCount64());
}

void Api_ReportUpscaler(OptiPlugin* plugin, const char* name, float gpuTimeMs)
{
    if (plugin == nullptr || name == nullptr || name[0] == '\0')
        return;

    std::lock_guard<std::mutex> lock(_reportedMutex);

    if (_reported.name != name)
        _reported.name = name;

    _reported.gpuTimeMs = std::isfinite(gpuTimeMs) && gpuTimeMs > 0.0f ? gpuTimeMs : 0.0f;
    _reported.at = GetTickCount64();
}

PluginStreamlineRoutes* FindStreamlineRoutes(OptiPlugin* plugin)
{
    for (auto& entry : _slRoutes)
    {
        if (entry.plugin == plugin)
            return &entry;
    }

    return nullptr;
}

bool CallStreamlineHooked(OptiStreamlineHookedFn hooked, HMODULE module, const uint32_t* version, void* userData)
{
    __try
    {
        hooked(module, version[0], version[1], version[2], userData);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// Installs the routes of one plugin on the hooked interposer, caller holds _slMutex
void InstallRoutes(PluginStreamlineRoutes& entry)
{
    if (_slModule == nullptr)
        return;

    std::vector<StreamlineRoute*> pending;

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    for (auto& route : entry.routes)
    {
        if (route.installed)
            continue;

        auto target = reinterpret_cast<void*>(KernelBaseProxy::GetProcAddress_()(_slModule, route.exportName.c_str()));
        if (target == nullptr)
        {
            LOG_WARN("[{}] Streamline route {}: not exported by this interposer", entry.plugin->name, route.exportName);
            continue;
        }

        *route.next = target;
        if (DetourAttach(route.next, route.handler) != NO_ERROR)
        {
            LOG_ERROR("[{}] Streamline route {}: attach failed", entry.plugin->name, route.exportName);
            *route.next = nullptr;
            continue;
        }

        pending.push_back(&route);
    }

    auto result = DetourTransactionCommit();
    if (result != NO_ERROR)
    {
        LOG_ERROR("[{}] Streamline routes: commit failed {:X}", entry.plugin->name, result);
        for (auto* route : pending)
            *route->next = nullptr;
        return;
    }

    for (auto* route : pending)
        route->installed = true;

    LOG_INFO("[{}] Installed {} Streamline route(s) on interposer {}.{}.{}", entry.plugin->name, pending.size(),
             _slVersion[0], _slVersion[1], _slVersion[2]);
}

// Tells one plugin which interposer is hooked, caller holds _slMutex. The plugin may register its routes from here.
void NotifyHooked(OptiPlugin* plugin)
{
    auto* entry = FindStreamlineRoutes(plugin);
    if (entry == nullptr || entry->hooked == nullptr || _slModule == nullptr)
        return;

    auto hooked = entry->hooked;
    auto userData = entry->hookedUserData;
    if (!CallStreamlineHooked(hooked, _slModule, _slVersion, userData))
    {
        LOG_ERROR("[{}] Crashed in its Streamline callback, it is not called again", plugin->name);
        if ((entry = FindStreamlineRoutes(plugin)) != nullptr)
            entry->hooked = nullptr;
    }
}

bool Api_RegisterStreamlineRoutes(OptiPlugin* plugin, const OptiStreamlineRoute* routes, uint32_t count)
{
    if (plugin == nullptr || routes == nullptr || count == 0)
        return false;

    std::vector<StreamlineRoute> copy;
    for (uint32_t i = 0; i < count; i++)
    {
        const auto& route = routes[i];
        if (route.exportName == nullptr || route.exportName[0] == '\0' || route.handler == nullptr ||
            route.next == nullptr)
        {
            LOG_ERROR("[{}] Streamline route {} is invalid, none registered", plugin->name, i);
            return false;
        }

        *route.next = nullptr;
        copy.push_back({ route.exportName, route.handler, route.next, false });
    }

    std::lock_guard<std::recursive_mutex> lock(_slMutex);

    auto* entry = FindStreamlineRoutes(plugin);
    if (entry != nullptr && !entry->routes.empty())
    {
        LOG_ERROR("[{}] Streamline routes are already registered", plugin->name);
        return false;
    }

    if (entry == nullptr)
    {
        _slRoutes.push_back({ plugin });
        entry = &_slRoutes.back();
    }

    entry->routes = std::move(copy);
    LOG_INFO("[{}] Registered {} Streamline route(s)", plugin->name, count);

    InstallRoutes(*entry);
    return true;
}

bool Api_SetStreamlineCallback(OptiPlugin* plugin, OptiStreamlineHookedFn hooked, void* userData)
{
    if (plugin == nullptr)
        return false;

    auto gate = _frameGenState.AcquireInstallGate();
    std::lock_guard<std::recursive_mutex> lock(_slMutex);

    auto* entry = FindStreamlineRoutes(plugin);
    if (entry == nullptr)
    {
        _slRoutes.push_back({ plugin });
        entry = &_slRoutes.back();
    }

    entry->hooked = hooked;
    entry->hookedUserData = userData;

    // The interposer may already be hooked (games that link it at startup)
    NotifyHooked(plugin);
    return true;
}

// ---- NGX ray reconstruction provider (version 4)
std::mutex _ngxRrMutex;
OptiNgxRayReconstruction _ngxRr {};
bool _ngxRrSet = false;

bool Api_RegisterNgxRayReconstruction(OptiPlugin* plugin, const OptiNgxRayReconstruction* provider)
{
    if (plugin == nullptr || provider == nullptr || provider->size < sizeof(OptiNgxRayReconstruction) ||
        provider->create == nullptr || provider->evaluate == nullptr || provider->release == nullptr)
        return false;

    std::lock_guard<std::mutex> lock(_ngxRrMutex);
    if (_ngxRrSet)
    {
        LOG_WARN("[{}] An NGX ray reconstruction provider is already registered", plugin->name);
        return false;
    }

    _ngxRr = *provider;
    _ngxRr.size = sizeof(OptiNgxRayReconstruction);
    _ngxRrSet = true;
    LOG_INFO("[{}] Registered as the NGX ray reconstruction provider", plugin->name);
    return true;
}

// ---- Work a plugin records into the game's command list (version 5)
// Per thread: pairs come from the game's thread inside its own call (slEvaluateFeature, NGX evaluate)
thread_local int _cmdListWorkDepth = 0;
thread_local bool _cmdListWorkRestore = false; // tracking was on at the outermost Begin: End restores
std::atomic<bool> _cmdListWorkLogged { false };
std::atomic<bool> _cmdListWorkEndLogged { false };

static std::string CmdListWorkOwner(OptiPlugin* plugin)
{
    return plugin != nullptr ? plugin->name : std::string("NGX ray reconstruction");
}

void Api_BeginExternalCommandListWork(OptiPlugin* plugin, void* commandList)
{
    if (commandList == nullptr || _cmdListWorkDepth++ > 0)
        return;

    auto config = Config::Instance();
    const bool restoreCompute = config->RestoreComputeSignature.value_or_default();
    const bool restoreGraphics = config->RestoreGraphicSignature.value_or_default();

    if (!_cmdListWorkLogged.exchange(true))
        LOG_INFO("[{}] Command list work bracket in use: restore compute {}, graphics {}, extended {}",
                 CmdListWorkOwner(plugin), restoreCompute, restoreGraphics,
                 config->ExtendedStateRestore.value_or_default());

    // Tracking already off: one of OptiScaler's own upscaler calls is running and restores itself
    _cmdListWorkRestore = D3D12Hooks::IsRootSignatureTrackingEnabled();
    if (!_cmdListWorkRestore)
        return;

    if (restoreCompute || restoreGraphics)
        D3D12Hooks::HookToCommandListLate(static_cast<ID3D12GraphicsCommandList*>(commandList));

    // The plugin's bindings must not be recorded as the game's
    D3D12Hooks::SetRootSignatureTracking(false);
}

void Api_EndExternalCommandListWork(OptiPlugin* plugin, void* commandList)
{
    if (commandList == nullptr || _cmdListWorkDepth == 0 || --_cmdListWorkDepth > 0)
        return;

    if (!_cmdListWorkRestore)
        return;

    _cmdListWorkRestore = false;
    auto* cmdList = static_cast<ID3D12GraphicsCommandList*>(commandList);

    if (!_cmdListWorkEndLogged.exchange(true))
        LOG_INFO("[{}] First command list work end: game root signature known {}", CmdListWorkOwner(plugin),
                 D3D12Hooks::CanRestoreRootSignature(cmdList));

    D3D12Hooks::RestoreRoot(cmdList);
    D3D12Hooks::SetRootSignatureTracking(true);
}

void Api_Section(const char* title)
{
    if (_draw == nullptr)
        return;

    _draw->card.reset();
    _draw->card.emplace(title);
}

void Api_Separator()
{
    if (_draw != nullptr)
        ImGui::Separator();
}

void Api_SameLine()
{
    if (_draw != nullptr)
        ImGui::SameLine();
}

void Api_Spacing()
{
    if (_draw != nullptr)
        ImGui::Spacing();
}

void Api_Disabled(bool disabled)
{
    if (_draw == nullptr || _draw->disabled == disabled)
        return;

    if (disabled)
        ImGui::BeginDisabled();
    else
        ImGui::EndDisabled();

    _draw->disabled = disabled;
}

void Api_ItemTooltip(const char* text)
{
    if (_draw != nullptr)
        ShowItemTooltip(text);
}

void Api_Text(const char* text)
{
    if (_draw != nullptr && text != nullptr)
        WrappedText(text, nullptr);
}

void Api_TextDisabled(const char* text)
{
    if (_draw == nullptr || text == nullptr)
        return;

    // Disabled color isn't tone mapped by the menu either
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

void Api_TextColored(float r, float g, float b, float a, const char* text)
{
    if (_draw == nullptr || text == nullptr)
        return;

    const ImVec4 color(r, g, b, a);
    WrappedText(text, &color);
}

bool Api_Button(const char* label) { return _draw != nullptr && label != nullptr && ImGui::Button(label); }

bool Api_Checkbox(const char* label, bool* value)
{
    return _draw != nullptr && label != nullptr && value != nullptr && ImGui::Checkbox(label, value);
}

bool Api_SliderFloat(const char* label, float* value, float min, float max, const char* format)
{
    if (_draw == nullptr || label == nullptr || value == nullptr)
        return false;

    return ImGui::SliderFloat(label, value, min, max, format != nullptr ? format : "%.3f",
                              ImGuiSliderFlags_AlwaysClamp);
}

bool Api_SliderInt(const char* label, int32_t* value, int32_t min, int32_t max, const char* format)
{
    if (_draw == nullptr || label == nullptr || value == nullptr)
        return false;

    return ImGui::SliderInt(label, value, min, max, format != nullptr ? format : "%d", ImGuiSliderFlags_AlwaysClamp);
}

bool Api_Combo(const char* label, int32_t* current, const char* const* items, int32_t itemCount)
{
    if (_draw == nullptr || label == nullptr || current == nullptr || (items == nullptr && itemCount > 0))
        return false;

    const bool validIndex = *current >= 0 && *current < itemCount && items[*current] != nullptr;
    const char* preview = validIndex ? items[*current] : "";
    bool changed = false;

    if (ImGui::BeginCombo(label, preview))
    {
        for (int32_t i = 0; i < itemCount; i++)
        {
            ImGui::PushID(i);

            const bool selected = *current == i;
            if (ImGui::Selectable(items[i] != nullptr ? items[i] : "", selected) && !selected)
            {
                *current = i;
                changed = true;
            }

            if (selected)
                ImGui::SetItemDefaultFocus();

            ImGui::PopID();
        }

        ImGui::EndCombo();
    }

    return changed;
}

bool Api_InputText(const char* label, char* buffer, size_t bufferSize)
{
    if (_draw == nullptr || label == nullptr || buffer == nullptr || bufferSize == 0)
        return false;

    return ImGui::InputText(label, buffer, bufferSize);
}

bool Api_ColorEdit(const char* label, float* rgba, bool withAlpha)
{
    if (_draw == nullptr || label == nullptr || rgba == nullptr)
        return false;

    return withAlpha ? ImGui::ColorEdit4(label, rgba) : ImGui::ColorEdit3(label, rgba);
}

float Api_GetMenuScale() { return _menuScale; }

bool Api_IsMenuOpen() { return MenuCommon::IsVisible(); }

bool Api_GetBool(OptiPlugin* plugin, const char* key, bool defaultValue)
{
    auto value = ReadValue(plugin, key);
    if (!value.has_value())
        return defaultValue;

    std::string lower = *value;
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return (char) std::tolower(c); });

    if (lower == "true" || lower == "1")
        return true;

    if (lower == "false" || lower == "0")
        return false;

    return defaultValue;
}

int32_t Api_GetInt(OptiPlugin* plugin, const char* key, int32_t defaultValue)
{
    auto value = ReadValue(plugin, key);
    if (!value.has_value())
        return defaultValue;

    return ParseNumber<int32_t>(*value).value_or(defaultValue);
}

float Api_GetFloat(OptiPlugin* plugin, const char* key, float defaultValue)
{
    auto value = ReadValue(plugin, key);
    if (!value.has_value())
        return defaultValue;

    return ParseNumber<float>(*value).value_or(defaultValue);
}

bool Api_GetString(OptiPlugin* plugin, const char* key, char* buffer, size_t bufferSize, const char* defaultValue)
{
    auto value = ReadValue(plugin, key);

    if (!value.has_value())
    {
        CopyUtf8(defaultValue != nullptr ? defaultValue : "", buffer, bufferSize);
        return false;
    }

    CopyUtf8(*value, buffer, bufferSize);
    return true;
}

void Api_SetBool(OptiPlugin* plugin, const char* key, bool value) { WriteValue(plugin, key, value ? "true" : "false"); }

void Api_SetInt(OptiPlugin* plugin, const char* key, int32_t value) { WriteValue(plugin, key, std::to_string(value)); }

// Shortest text that reads back as the same float
void Api_SetFloat(OptiPlugin* plugin, const char* key, float value)
{
    WriteValue(plugin, key, std::format("{}", value));
}

void Api_SetString(OptiPlugin* plugin, const char* key, const char* value)
{
    WriteValue(plugin, key, value != nullptr ? value : "");
}

void Api_ResetValue(OptiPlugin* plugin, const char* key)
{
    if (plugin != nullptr && key != nullptr)
        Config::Instance()->DeleteRawValue(plugin->section.c_str(), key);
}

bool Api_SaveSettings(OptiPlugin* plugin)
{
    if (plugin == nullptr)
        return false;

    return Config::Instance()->SaveRawValues();
}

void Api_Log(OptiPlugin* plugin, OptiLogLevel level, const char* message)
{
    if (plugin == nullptr || message == nullptr)
        return;

    switch (level)
    {
    case OptiLog_Debug:
        LOG_DEBUG("[{}] {}", plugin->name, message);
        break;
    case OptiLog_Warn:
        LOG_WARN("[{}] {}", plugin->name, message);
        break;
    case OptiLog_Error:
        LOG_ERROR("[{}] {}", plugin->name, message);
        break;
    default:
        LOG_INFO("[{}] {}", plugin->name, message);
        break;
    }
}

// Plugin interface 8: the WrongGPU page (drawn by menu/WrongGpuPage.cpp) ------------------------------

wronggpu_page::Ctx DrawCtx()
{
    wronggpu_page::Ctx ctx;
    ctx.scale = _menuScale;
    ctx.map = _draw != nullptr ? _draw->colorMap : nullptr;
    ctx.disabled = _draw != nullptr && _draw->disabled;
    return ctx;
}

bool Api_RegisterHomeCard(OptiPlugin* plugin, uint32_t card, int32_t order, OptiDrawTabFn draw, OptiDrawTabFn drawAdvanced,
                          void* userData)
{
    if (plugin == nullptr || draw == nullptr ||
        (card != wronggpu_home::kUpscaling && card != wronggpu_home::kFrameGeneration))
        return false;

    const char* title = card == wronggpu_home::kUpscaling ? "Upscaling" : "Frame generation";

    std::lock_guard<std::mutex> lock(_mutex);
    if (std::ranges::any_of(_homeCards, [&](const HomeCard& c) { return c.plugin == plugin && c.card == card; }))
        return false;

    HomeCard entry;
    entry.plugin = plugin;
    entry.card = card;
    entry.order = order;
    entry.main = std::make_shared<PluginTab>();
    entry.main->plugin = plugin;
    entry.main->name = title;
    entry.main->draw = draw;
    entry.main->userData = userData;
    if (drawAdvanced != nullptr)
    {
        entry.advanced = std::make_shared<PluginTab>();
        entry.advanced->plugin = plugin;
        entry.advanced->name = std::string(title) + " Advanced";
        entry.advanced->draw = drawAdvanced;
        entry.advanced->userData = userData;
    }

    // By card, then order; equal orders keep the registration order
    const auto at = std::upper_bound(_homeCards.begin(), _homeCards.end(), entry,
                                     [](const HomeCard& a, const HomeCard& b)
                                     { return a.card != b.card ? a.card < b.card : a.order < b.order; });
    _homeCards.insert(at, std::move(entry));

    LOG_INFO("[{}] Registered a WrongGPU page card: {} (order {})", plugin->name, title, order);
    return true;
}

void Api_ReportHomeStatus(OptiPlugin* plugin, uint32_t slot, const char* word, const char* value, uint32_t severity)
{
    if (plugin == nullptr)
        return;

    std::lock_guard<std::mutex> lock(_homeMutex);
    _homeBoard.Report(slot, word, value, severity, GetTickCount64());
}

bool Api_Segmented(const char* id, int32_t* current, const char* const* items, const uint32_t* states, int32_t itemCount)
{
    return _draw != nullptr && wronggpu_page::Segmented(DrawCtx(), id, current, items, states, itemCount);
}

bool Api_Toggle(const char* label, bool* value) { return _draw != nullptr && wronggpu_page::Toggle(DrawCtx(), label, value); }

bool Api_PrimaryButton(const char* label) { return _draw != nullptr && wronggpu_page::PrimaryButton(DrawCtx(), label); }

void Api_Badge(const char* text, uint32_t severity)
{
    if (_draw != nullptr && text != nullptr)
        wronggpu_page::Badge(DrawCtx(), text, severity);
}

void Api_Heading(const char* text, float scale, const char* note)
{
    if (_draw != nullptr)
        wronggpu_page::Heading(DrawCtx(), text, scale, note);
}

void Api_ProgressIndeterminate(const char* id)
{
    (void) id;
    if (_draw != nullptr)
        wronggpu_page::ProgressIndeterminate(DrawCtx());
}

void Api_LockedValue(const char* value, const char* note)
{
    if (_draw != nullptr)
        wronggpu_page::LockedValue(DrawCtx(), value, note);
}

void Api_Step(int32_t number, const char* text)
{
    if (_draw != nullptr)
        wronggpu_page::Step(DrawCtx(), number, text);
}

int32_t Api_UpscalerEntry(OptiPlugin* plugin, const char* name)
{
    if (plugin == nullptr || name == nullptr || _draw == nullptr)
        return -1;

    return MenuCommon::WrongGpuUpscalerEntry(name);
}

bool Api_SelectUpscalerEntry(OptiPlugin* plugin, const char* name, bool playerPick)
{
    if (plugin == nullptr || name == nullptr || _draw == nullptr)
        return false;

    const bool done = MenuCommon::SelectWrongGpuUpscalerEntry(name, playerPick);
    if (playerPick || !done)
        LOG_INFO("[{}] {} {}: {}", plugin->name, playerPick ? "Picked" : "Version box shows", name,
                 done ? "done" : "not done");
    return done;
}

const OptiPluginApi _api = {
    .size = sizeof(OptiPluginApi),
    .version = OPTI_PLUGIN_API_VERSION,

    .RegisterTab = Api_RegisterTab,

    .Section = Api_Section,
    .Separator = Api_Separator,
    .SameLine = Api_SameLine,
    .Spacing = Api_Spacing,
    .Disabled = Api_Disabled,
    .ItemTooltip = Api_ItemTooltip,

    .Text = Api_Text,
    .TextDisabled = Api_TextDisabled,
    .TextColored = Api_TextColored,

    .Button = Api_Button,
    .Checkbox = Api_Checkbox,
    .SliderFloat = Api_SliderFloat,
    .SliderInt = Api_SliderInt,
    .Combo = Api_Combo,
    .InputText = Api_InputText,
    .ColorEdit = Api_ColorEdit,

    .GetMenuScale = Api_GetMenuScale,
    .IsMenuOpen = Api_IsMenuOpen,

    .GetBool = Api_GetBool,
    .GetInt = Api_GetInt,
    .GetFloat = Api_GetFloat,
    .GetString = Api_GetString,
    .SetBool = Api_SetBool,
    .SetInt = Api_SetInt,
    .SetFloat = Api_SetFloat,
    .SetString = Api_SetString,
    .ResetValue = Api_ResetValue,
    .SaveSettings = Api_SaveSettings,

    .Log = Api_Log,

    .RegisterCustomCard = Api_RegisterCustomCard,
    .ReportUpscaler = Api_ReportUpscaler,

    .RegisterStreamlineRoutes = Api_RegisterStreamlineRoutes,
    .SetStreamlineCallback = Api_SetStreamlineCallback,

    .RegisterNgxRayReconstruction = Api_RegisterNgxRayReconstruction,

    .BeginExternalCommandListWork = Api_BeginExternalCommandListWork,
    .EndExternalCommandListWork = Api_EndExternalCommandListWork,

    .ReportFrameGeneration = Api_ReportFrameGeneration,
    .RegisterFrameGenSection = Api_RegisterFrameGenSection,

    .RenderOverlayLayer = Api_RenderOverlayLayer,
    .ReportOverlayVisibility = Api_ReportOverlayVisibility,
    .ReportFrameGenerationSeverity = Api_ReportFrameGenerationSeverity,

    .RegisterHomeCard = Api_RegisterHomeCard,
    .ReportHomeStatus = Api_ReportHomeStatus,
    .Segmented = Api_Segmented,
    .Toggle = Api_Toggle,
    .PrimaryButton = Api_PrimaryButton,
    .Badge = Api_Badge,
    .Heading = Api_Heading,
    .ProgressIndeterminate = Api_ProgressIndeterminate,
    .LockedValue = Api_LockedValue,
    .Step = Api_Step,
    .UpscalerEntry = Api_UpscalerEntry,
    .SelectUpscalerEntry = Api_SelectUpscalerEntry,

    .ReportFrameGenerationTime = Api_ReportFrameGenerationTime,
};

// Runs one tab or card callback with the widget state set up, a crash in it disables that entry
void DrawEntry(PluginTab& tab, float menuScale, ImVec4 (*colorMap)(const ImVec4&), bool asCard, float itemWidth = 0.0f)
{
    _menuScale = menuScale;

    if (tab.faulted)
    {
        ImGui::TextColored(colorMap(ImVec4(1.0f, 0.4f, 0.4f, 1.0f)), "%s",
                           asCard ? "A plugin crashed while drawing its card and it was disabled.\nCheck the log for details."
                                  : "This plugin crashed while drawing its tab and was disabled.\nCheck the log for details.");
        return;
    }

    // Lock isn't held while the plugin runs, it can register more tabs from here
    TabDrawState state;
    state.colorMap = colorMap;

    // A card's content goes into a card with its title, a tab starts its cards itself
    if (asCard)
        state.card.emplace(tab.name.c_str());

    ImGuiErrorRecoveryState recovery;
    ImGui::ErrorRecoveryStoreState(&recovery);

    ImGui::PushID(tab.plugin->name.c_str());
    ImGui::PushID(tab.name.c_str());
    // A home card's widgets fill the card (-FLT_MIN), a tab's and a Custom card's are 220 wide
    ImGui::PushItemWidth(itemWidth != 0.0f ? itemWidth : 220.0f * menuScale);

    _draw = &state;
    const bool finished = CallDraw(tab.draw, tab.userData);
    _draw = nullptr;

    if (!finished)
    {
        LOG_ERROR("[{}] Crashed while drawing {} {}, disabling it", tab.plugin->name, asCard ? "card" : "tab", tab.name);
        tab.faulted = true;

        // Closes whatever was left open when the plugin crashed, popups of a combo for example.
        // Also pops the IDs and the disabled state from above, but not the item width.
        auto& io = ImGui::GetIO();
        const bool enableAssert = io.ConfigErrorRecoveryEnableAssert;
        const bool enableTooltip = io.ConfigErrorRecoveryEnableTooltip;
        io.ConfigErrorRecoveryEnableAssert = false;
        io.ConfigErrorRecoveryEnableTooltip = false;

        ImGui::ErrorRecoveryTryToRecoverState(&recovery);

        io.ConfigErrorRecoveryEnableAssert = enableAssert;
        io.ConfigErrorRecoveryEnableTooltip = enableTooltip;

        ImGui::PopItemWidth();
        state.card.reset();
        return;
    }

    if (state.disabled)
        ImGui::EndDisabled();

    state.card.reset();

    ImGui::PopItemWidth();
    ImGui::PopID();
    ImGui::PopID();
}
} // namespace

void PluginApi::InitPlugin(HMODULE module, PFN_OptiPluginInit init, const std::filesystem::path& path)
{
    if (module == nullptr || init == nullptr)
        return;

    OptiPlugin* plugin = nullptr;

    {
        std::lock_guard<std::mutex> lock(_mutex);

        // Late loaded plugins can be reported more than once
        if (std::ranges::find(_initedModules, module) != _initedModules.end())
            return;

        _initedModules.push_back(module);

        // Name shouldn't change when the plugin is switched to late loading
        std::string name = wstring_to_string(path.stem().wstring());
        constexpr std::string_view lateSuffix = "-loadlate";

        if (name.size() > lateSuffix.size())
        {
            std::string tail = name.substr(name.size() - lateSuffix.size());
            std::ranges::transform(tail, tail.begin(), [](unsigned char c) { return (char) std::tolower(c); });

            if (tail == lateSuffix)
                name.resize(name.size() - lateSuffix.size());
        }

        auto& created = _plugins.emplace_back(std::make_unique<OptiPlugin>());
        created->name = name;
        created->section = "Plugin." + name;
        plugin = created.get();
    }

    LOG_INFO("Initializing plugin API for {}", plugin->name);

    bool accepted = false;
    bool finished = false;
    {
        auto gate = _frameGenState.AcquireInstallGate();
        finished = CallInit(init, &_api, plugin, &accepted);
        if (!finished || !accepted)
            Api_ReportFrameGeneration(plugin, nullptr, nullptr, nullptr, nullptr, 0.0f, 0.0f, false);
    }

    if (finished && accepted)
        return;

    if (!finished)
        LOG_ERROR("[{}] Crashed in OptiPluginInit, its tabs are removed", plugin->name);
    else
        LOG_INFO("[{}] Declined the plugin API", plugin->name);

    std::lock_guard<std::mutex> lock(_mutex);
    std::erase_if(_tabs, [plugin](const auto& tab) { return tab->plugin == plugin; });
    std::erase_if(_cards, [plugin](const auto& card) { return card->plugin == plugin; });
    std::erase_if(_frameGenSections, [plugin](const auto& section) { return section->plugin == plugin; });
    std::erase_if(_homeCards, [plugin](const auto& card) { return card.plugin == plugin; });
}

std::vector<PluginApi::TabInfo> PluginApi::GetTabs()
{
    std::lock_guard<std::mutex> lock(_mutex);

    std::vector<TabInfo> tabs;
    tabs.reserve(_tabs.size());

    for (const auto& tab : _tabs)
        tabs.push_back({ tab->name, tab->description });

    return tabs;
}

void PluginApi::DrawTab(size_t index, float menuScale, ImVec4 (*colorMap)(const ImVec4&))
{
    std::shared_ptr<PluginTab> tab;

    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (index >= _tabs.size())
            return;

        tab = _tabs[index];
    }

    DrawEntry(*tab, menuScale, colorMap, false);
}

bool PluginApi::DrawCustomCards(float menuScale, ImVec4 (*colorMap)(const ImVec4&))
{
    std::vector<std::shared_ptr<PluginTab>> cards;

    {
        std::lock_guard<std::mutex> lock(_mutex);
        cards = _cards;
    }

    for (const auto& card : cards)
        DrawEntry(*card, menuScale, colorMap, true);

    return !cards.empty();
}

// Plugin interface 8: the WrongGPU page ------------------------------

namespace
{
wronggpu_home::View HomeViewNow()
{
    std::lock_guard<std::mutex> lock(_homeMutex);
    return wronggpu_home::Describe(_homeBoard, GetTickCount64());
}

struct HomeDrawState
{
    std::vector<HomeCard> cards;
    float menuScale = 1.0f;
    ImVec4 (*colorMap)(const ImVec4&) = nullptr;
};

// The page's CardSource: each plugin callback runs inside DrawEntry's crash guard, widgets filling the card
bool HomeHasContent(uint32_t card, void* user)
{
    const auto* s = static_cast<HomeDrawState*>(user);
    return std::ranges::any_of(s->cards, [card](const HomeCard& c) { return c.card == card; });
}

bool HomeHasAdvanced(uint32_t card, void* user)
{
    const auto* s = static_cast<HomeDrawState*>(user);
    return std::ranges::any_of(s->cards, [card](const HomeCard& c) { return c.card == card && c.advanced != nullptr; });
}

void HomeDrawCard(uint32_t card, bool advanced, void* user)
{
    auto* s = static_cast<HomeDrawState*>(user);
    for (const auto& entry : s->cards)
    {
        if (entry.card != card)
            continue;
        const auto& tab = advanced ? entry.advanced : entry.main;
        if (tab != nullptr)
            DrawEntry(*tab, s->menuScale, s->colorMap, false, -FLT_MIN);
    }
}

wronggpu_page::Ctx HostCtx(float menuScale, ImVec4 (*colorMap)(const ImVec4&))
{
    wronggpu_page::Ctx ctx;
    ctx.scale = menuScale;
    ctx.map = colorMap;
    return ctx;
}
} // namespace

bool PluginApi::HasHomePage()
{
    std::lock_guard<std::mutex> lock(_mutex);
    return !_homeCards.empty();
}

void PluginApi::DrawHomePage(float menuScale, ImVec4 (*colorMap)(const ImVec4&))
{
    _menuScale = menuScale;

    HomeDrawState state;
    state.menuScale = menuScale;
    state.colorMap = colorMap;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        state.cards = _homeCards;
    }

    // The plugins report from their card callbacks, so the bar shows what the last frame's cards said
    wronggpu_page::CardSource source;
    source.hasContent = HomeHasContent;
    source.hasAdvanced = HomeHasAdvanced;
    source.draw = HomeDrawCard;
    source.user = &state;
    wronggpu_page::DrawPage(HostCtx(menuScale, colorMap), HomeViewNow(), source);
}

void PluginApi::DrawHomeStateDot(ImVec2 center, float menuScale, ImVec4 (*colorMap)(const ImVec4&))
{
    wronggpu_page::DrawStateDot(HostCtx(menuScale, colorMap), center, HomeViewNow().pillSeverity);
}

float PluginApi::HomeSaveStateWidth(float menuScale)
{
    return wronggpu_page::SaveStateWidth(HostCtx(menuScale, nullptr), HomeViewNow());
}

void PluginApi::DrawHomeSaveState(float menuScale, ImVec4 (*colorMap)(const ImVec4&))
{
    wronggpu_page::DrawSaveState(HostCtx(menuScale, colorMap), HomeViewNow());
}

void PluginApi::DrawSidebarRow(const ImVec4& color, const std::string& full, bool upscalerRow, const char* tooltip)
{
    // The SR row can name the running model's mode from the page ("Model M Fast"), only while the page shows
    const std::string pageValue = upscalerRow && HasHomePage() ? HomeViewNow().bar[0].value : std::string();
    wronggpu_page::SidebarRow(color, full, pageValue, tooltip);
}

ExternalFrameGenerationActivity PluginApi::ExternalFrameGeneration()
{
    return _frameGenState.Activity(GetTickCount64());
}

bool PluginApi::HasExternalFrameGeneration() { return _frameGenState.HasOwner(); }

WrongGpuOverlay::Decision PluginApi::OverlayLayerVisibility(bool layerFrame)
{
    const bool owner = _frameGenState.HasOwner();
    std::lock_guard<std::mutex> lock(_overlayMutex);
    _overlayGate.NoteOverlayFrame(layerFrame); // one call per overlay frame (MenuCommon::RenderMenu)
    return _overlayGate.Evaluate(owner, GetTickCount64());
}

bool PluginApi::ShouldLogOverlayRefusal(const std::string& reason)
{
    std::lock_guard<std::mutex> lock(_overlayMutex);
    return _overlayRefusalLog.Should(reason, GetTickCount64());
}

bool PluginApi::ReserveNativeFrameGeneration() { return _frameGenState.ReserveNative(); }

void PluginApi::NoteSwapChainCreation() { _frameGenState.NoteSwapChainCreation(); }

PluginApi::FrameGenerationReport PluginApi::ReportedFrameGeneration()
{
    return _frameGenState.Snapshot(GetTickCount64());
}

void PluginApi::DrawFrameGenSections(float menuScale, ImVec4 (*colorMap)(const ImVec4&))
{
    std::vector<std::shared_ptr<PluginTab>> sections;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        sections = _frameGenSections;
    }

    for (const auto& section : sections)
    {
        ImGui::Spacing();
        DrawEntry(*section, menuScale, colorMap, false);
    }
}

WrongGpuFrameGenTime::Shown PluginApi::ReportedFrameGenerationTime()
{
    const bool owner = _frameGenState.HasOwner();
    const bool generating = owner && _frameGenState.Snapshot(GetTickCount64()).generating;
    std::lock_guard<std::mutex> lock(_frameGenTimeMutex);
    return WrongGpuFrameGenTime::Evaluate(owner, generating, _frameGenTime, GetTickCount64());
}

bool PluginApi::ReportedUpscaler(std::string* name, float* gpuTimeMs)
{
    std::lock_guard<std::mutex> lock(_reportedMutex);

    if (_reported.at == 0 || GetTickCount64() - _reported.at > 500)
        return false;

    if (name != nullptr)
        *name = _reported.name;

    if (gpuTimeMs != nullptr)
        *gpuTimeMs = _reported.gpuTimeMs;

    return true;
}

void PluginApi::OnInterposerHooked(HMODULE module, uint32_t major, uint32_t minor, uint32_t patch)
{
    auto gate = _frameGenState.AcquireInstallGate();
    std::lock_guard<std::recursive_mutex> lock(_slMutex);

    _slModule = module;
    _slVersion[0] = major;
    _slVersion[1] = minor;
    _slVersion[2] = patch;

    // Callbacks first (a plugin checks the version and registers its routes there), then every registered route
    std::vector<OptiPlugin*> plugins;
    for (auto& entry : _slRoutes)
        plugins.push_back(entry.plugin);

    for (auto* plugin : plugins)
        NotifyHooked(plugin);

    for (auto& entry : _slRoutes)
        InstallRoutes(entry);
}

void PluginApi::OnInterposerUnhooking()
{
    std::lock_guard<std::recursive_mutex> lock(_slMutex);

    if (_slModule == nullptr)
        return;

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    for (auto& entry : _slRoutes)
    {
        for (auto& route : entry.routes)
        {
            if (route.installed)
                DetourDetach(route.next, route.handler);
        }
    }

    auto result = DetourTransactionCommit();
    if (result != NO_ERROR)
        LOG_ERROR("Streamline routes: detach failed {:X}", result);

    for (auto& entry : _slRoutes)
    {
        for (auto& route : entry.routes)
        {
            if (route.installed)
            {
                *route.next = nullptr;
                route.installed = false;
            }
        }
    }

    _slModule = nullptr;
}

void PluginApi::BeginCommandListWork(OptiPlugin* plugin, void* commandList)
{
    Api_BeginExternalCommandListWork(plugin, commandList);
}

void PluginApi::EndCommandListWork(OptiPlugin* plugin, void* commandList)
{
    Api_EndExternalCommandListWork(plugin, commandList);
}

const OptiNgxRayReconstruction* PluginApi::NgxRayReconstruction()
{
    std::lock_guard<std::mutex> lock(_ngxRrMutex);
    return _ngxRrSet ? &_ngxRr : nullptr;
}
