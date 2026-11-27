#include "pch.h"
#include "ll_antilag2.h"
#include <nvapi/fakenvapi/log.h>
#include <hooks/Amdxc64_Hooks.h>
#include <plugins/PluginApi.h>

unsigned int AntiLag2::desired_max_fps() const
{
    const uint32_t intervalUs = minimum_interval_us.load(std::memory_order_acquire);
    return intervalUs > 0 ? static_cast<unsigned int>(std::round(1000000.0f / intervalUs)) : 0u;
}

HRESULT AntiLag2::apply_pacing_decision(const AntiLag2ExternalFgPacingController::SleepDecision& decision)
{
    if (decision.logSuspendedOnce)
    {
        LOG_INFO("External frame generation is active; suspending FSR Anti-Lag 2.0 pacing while generating");
    }
    else if (decision.logSuspendedTransition)
    {
        LOG_DEBUG("External frame generation is active; suspending FSR Anti-Lag 2.0 pacing while generating");
    }
    else if (decision.logResumedTransition)
    {
        LOG_DEBUG("External frame generation stopped; resuming FSR Anti-Lag 2.0 pacing");
    }

    if (decision.action == AntiLag2ExternalFgPacingController::UpdateAction::Skip)
        return S_OK;

    HRESULT result = {};

    if (dx12_ctx.m_pAntiLagAPI)
        result = AMD::AntiLag2DX12::Update(&dx12_ctx, decision.updateEnabled, decision.updateMaxFps);
    else if (dx11_ctx.m_pAntiLagAPI)
        result = AMD::AntiLag2DX11::Update(&dx11_ctx, decision.updateEnabled, decision.updateMaxFps);

    LOG_TRACE_LOWLATENCY("FSR Anti-Lag 2.0 Call Spot: {} (action: {}, enabled: {}, max_fps: {})",
                         current_call_spot == CallSpot::SimulationStart ? "SimulationStart" : "SleepCall",
                         decision.action == AntiLag2ExternalFgPacingController::UpdateAction::DisableDriver
                             ? "DisableDriver"
                             : "Pace",
                         decision.updateEnabled, decision.updateMaxFps);

    return result;
}

void AntiLag2::set_fg_type(bool interpolated, uint64_t frame_id)
{
    AMD::AntiLag2DX12::SetFrameGenFrameType(&dx12_ctx, interpolated);
}

bool AntiLag2::init(IUnknown* pDevice)
{
    if (!dx12_ctx.m_pAntiLagAPI && !dx11_ctx.m_pAntiLagAPI && pDevice)
    {
        ID3D12Device* device = nullptr;

        // Specifically for Linux where the amdxc64.dll may not be loaded yet
        {
            std::scoped_lock lock(amdxc64_load_mutex);
            LoadLibraryA("amdxc64.dll");
            amdxc64_load_times++;
        }

        HRESULT hr = pDevice->QueryInterface(__uuidof(ID3D12Device), reinterpret_cast<void**>(&device));
        if (hr == S_OK)
        {
            Amdxc64Hooks::giveGameAl2Proxy = false;
            ScopedSkipVulkanHooks skipVulkanHooks {};
            HRESULT init_return = AMD::AntiLag2DX12::Initialize(&dx12_ctx, device);
            Amdxc64Hooks::giveGameAl2Proxy = true;
            if (init_return == S_OK)
            {
                pacing_controller.Reset();
                LOG_INFO("FSR Anti-Lag 2.0 DX12 initialized");
                return true;
            }
            else
            {
                LOG_INFO("FSR Anti-Lag 2.0 DX12 initialization failed");
            }
        }
        else
        {
            // dxvk + windows, antilag2 dx11 calls vkCreateDevice late and kills the overlay
            ScopedSkipVulkanHooks skipVulkanHooks {};
            HRESULT init_return = AMD::AntiLag2DX11::Initialize(&dx11_ctx);
            if (init_return == S_OK)
            {
                pacing_controller.Reset();
                LOG_INFO("FSR Anti-Lag 2.0 DX11 initialized");
                return true;
            }
            else
            {
                LOG_INFO("FSR Anti-Lag 2.0 DX11 initialization failed");
            }
        }
    }
    else
    {
        LOG_WARN("Initialization of FSR Anti-Lag 2.0 was attempted while the context is not null");
    }

    return false;
}

void AntiLag2::deinit()
{
    {
        std::scoped_lock lock(amdxc64_load_mutex);

        const auto module = GetModuleHandleA("amdxc64.dll");
        for (uint64_t i = 0; i < amdxc64_load_times; i++)
            FreeLibrary(module);

        amdxc64_load_times = 0;
    }

    if (dx12_ctx.m_pAntiLagAPI)
    {
        // WAR for AL2 not deiniting properly when it's enabled
        AMD::AntiLag2DX12::Update(&dx12_ctx, false, 0);

        if (!AMD::AntiLag2DX12::DeInitialize(&dx12_ctx))
            LOG_INFO("FSR Anti-Lag 2.0 DX12 deinitialized");
    }

    if (dx11_ctx.m_pAntiLagAPI && !AMD::AntiLag2DX11::DeInitialize(&dx11_ctx))
        LOG_INFO("FSR Anti-Lag 2.0 DX11 deinitialized");

    pacing_controller.Reset();
}

void* AntiLag2::get_tech_context()
{
    if (dx12_ctx.m_pAntiLagAPI)
        return &dx12_ctx;
    else if (dx11_ctx.m_pAntiLagAPI)
        return &dx11_ctx;

    return nullptr;
}

void AntiLag2::get_sleep_status(SleepParams* sleep_params)
{
    sleep_params->low_latency_enabled = is_enabled();
    sleep_params->fullscreen_vrr = true;
    sleep_params->control_panel_vsync_override = false;
}

void AntiLag2::set_sleep_mode(SleepMode* sleep_mode)
{
    // UNUSED:
    // low_latency_boost
    // use_markers_to_optimize

    low_latency_enabled = sleep_mode->low_latency_enabled;
    al2_low_latency_enabled.store(sleep_mode->low_latency_enabled, std::memory_order_release);
    minimum_interval_us.store(
        sleep_mode->minimum_interval_us,
        std::memory_order_release); // don't convert to fps due to fg fps limit fallback using intervals
}

void AntiLag2::sleep(std::optional<uint32_t> frame_id)
{
    const bool externalFgGenerating = PluginApi::ExternalFrameGeneration().generating;
    const auto decision = pacing_controller.OnSleep(is_enabled(), desired_max_fps(), externalFgGenerating);
    current_call_spot =
        pacing_controller.CurrentCallSpot() == AntiLag2ExternalFgPacingController::CallSpot::SimulationStart
            ? CallSpot::SimulationStart
            : CallSpot::SleepCall;
    apply_pacing_decision(decision);
}

void AntiLag2::set_marker(IUnknown* pDevice, const MarkerParams& marker_params)
{
    switch (marker_params.marker_type)
    {
    case MarkerType::SIMULATION_START:
    {
        const bool externalFgGenerating = PluginApi::ExternalFrameGeneration().generating;
        const auto decision =
            pacing_controller.OnSimulationStart(is_enabled(), desired_max_fps(), externalFgGenerating);
        current_call_spot =
            pacing_controller.CurrentCallSpot() == AntiLag2ExternalFgPacingController::CallSpot::SimulationStart
                ? CallSpot::SimulationStart
                : CallSpot::SleepCall;
        apply_pacing_decision(decision);
        break;
    }

    case MarkerType::PRESENT_START:
        if (AntiLag2ExternalFgPacingController::ShouldMarkEndOfFrame(PluginApi::ExternalFrameGeneration().generating))
            AMD::AntiLag2DX12::MarkEndOfFrameRendering(&dx12_ctx);
        break;
    }
}

void AntiLag2::set_async_marker(IUnknown* pCommandQueue, const MarkerParams& marker_params)
{
    if (marker_params.marker_type == MarkerType::OUT_OF_BAND_PRESENT_START)
    {
        if (!AntiLag2ExternalFgPacingController::ShouldForwardAsyncFrameType(
                PluginApi::ExternalFrameGeneration().generating))
        {
            return;
        }

        static uint64_t previous_frame_id = marker_params.frame_id;
        set_fg_type(marker_params.interpolated.value_or(previous_frame_id == marker_params.frame_id),
                    marker_params.frame_id);
        previous_frame_id = marker_params.frame_id;
    }
}
