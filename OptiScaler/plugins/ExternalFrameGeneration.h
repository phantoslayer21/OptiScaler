#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <utility>

// The v6 report counts output presents and real frames over the same sample.
struct ExternalFrameGenerationActivity
{
    bool generating = false;
    double outputPerBase = 1.0;

    static ExternalFrameGenerationActivity FromReport(bool generating, float outputFps, float baseFps)
    {
        if (!generating)
            return {};

        if (outputFps <= 0.0f || baseFps <= 0.0f || !std::isfinite(outputFps) || !std::isfinite(baseFps))
            return { true, 2.0 };

        const auto ratio = static_cast<double>(outputFps) / baseFps;
        return { true, std::clamp(ratio, 1.0, 16.0) };
    }

    uint32_t PresentsPerBase() const { return static_cast<uint32_t>(std::ceil(outputPerBase)); }

    uint32_t BaseIntervalUs(float outputFps) const
    {
        if (outputFps <= 0.0f || !std::isfinite(outputFps))
            return 0;
        const auto interval = std::round(1'000'000.0 * outputPerBase / outputFps);
        return static_cast<uint32_t>(std::min(interval, static_cast<double>((std::numeric_limits<uint32_t>::max)())));
    }
};

struct ExternalFrameGenerationReport
{
    std::string name, state, text, input;
    float displayedFps = 0.0f;
    float baseFps = 0.0f;
    bool generating = false;
};

// Quantizes the measured output/base ratio to 0.05 steps with hysteresis so finite-window FPS jitter
// does not repeatedly re-apply Reflex/InputCommon sleep modes.
class ExternalFrameGenerationRatioFilter
{
  public:
    static double Quantize(double ratio)
    {
        const double clamped = std::clamp(ratio, 1.0, 16.0);
        return std::round(clamped * 20.0) / 20.0;
    }

    double Update(bool generating, float outputFps, float baseFps)
    {
        if (!generating)
        {
            Reset();
            return 1.0;
        }

        if (outputFps <= 0.0f || baseFps <= 0.0f || !std::isfinite(outputFps) || !std::isfinite(baseFps))
        {
            if (!_active)
            {
                _active = true;
                _ratio = 2.0;
            }
            return _ratio;
        }

        const double raw = std::clamp(static_cast<double>(outputFps) / baseFps, 1.0, 16.0);
        const double quantized = Quantize(raw);
        if (!_active)
        {
            _active = true;
            _ratio = quantized;
            return _ratio;
        }

        const double deadband = (std::max)(0.10, _ratio * 0.08);
        if (std::abs(raw - _ratio) >= deadband)
            _ratio = quantized;
        return _ratio;
    }

    void Reset()
    {
        _active = false;
        _ratio = 1.0;
    }

    double Current() const { return _active ? _ratio : 1.0; }

  private:
    bool _active = false;
    double _ratio = 1.0;
};

inline bool IsExternalFrameGenerationFresh(uint64_t reportedAt, uint64_t now)
{
    return reportedAt != 0 && now >= reportedAt && now - reportedAt <= 500;
}

// Access is serialized with the plugin report. Once creation starts, a new owner cannot intercept that swap chain.
class ExternalFrameGenerationOwner
{
  public:
    enum class ClaimResult
    {
        Accepted,
        Busy,
        SwapChainStarted,
    };

    ClaimResult Claim(const void* plugin)
    {
        if (plugin == nullptr || _native || (_plugin != nullptr && _plugin != plugin))
            return ClaimResult::Busy;
        if (_plugin == nullptr && _swapChainStarted)
            return ClaimResult::SwapChainStarted;
        if (_plugin == plugin && _claimPending)
        {
            if (_swapChainStarted)
            {
                _plugin = nullptr;
                _claimPending = false;
                return ClaimResult::SwapChainStarted;
            }
            _claimPending = false;
            return ClaimResult::Accepted;
        }
        if (_plugin == nullptr)
        {
            _plugin = plugin;
            _claimPending = _installDepth > 0;
        }
        return ClaimResult::Accepted;
    }

    bool Release(const void* plugin)
    {
        if (plugin == nullptr || _plugin != plugin)
            return false;
        _plugin = nullptr;
        _claimPending = false;
        return true;
    }

    bool ReserveNative()
    {
        if (HasPlugin())
            return false;
        _native = true;
        return true;
    }

    void BeginInstall() { ++_installDepth; }

    void EndInstall()
    {
        if (_installDepth > 0 && --_installDepth == 0)
            _claimPending = false;
    }

    bool HasPlugin() const { return _plugin != nullptr; }
    void NoteSwapChainCreation() { _swapChainStarted = true; }

  private:
    const void* _plugin = nullptr;
    bool _native = false;
    bool _swapChainStarted = false;
    bool _claimPending = false;
    uint32_t _installDepth = 0;
};

// Coordinates plugin claim+transport installation against swap-chain creation, stabilizes reported ratios,
// and keeps ownership-scoped host gates (native FG enablement and native GPU timer reads) independent of
// transient generating-flag transitions.
class ExternalFrameGenerationState
{
  public:
    using ClaimResult = ExternalFrameGenerationOwner::ClaimResult;

    class ScopedInstallGate
    {
      public:
        explicit ScopedInstallGate(ExternalFrameGenerationState& state) : _state(&state)
        {
            _state->_gateMutex.lock();
            std::lock_guard<std::mutex> lock(_state->_mutex);
            _state->_owner.BeginInstall();
        }
        ~ScopedInstallGate()
        {
            if (_state != nullptr)
            {
                {
                    std::lock_guard<std::mutex> lock(_state->_mutex);
                    _state->_owner.EndInstall();
                }
                _state->_gateMutex.unlock();
            }
        }
        ScopedInstallGate(const ScopedInstallGate&) = delete;
        ScopedInstallGate& operator=(const ScopedInstallGate&) = delete;
        ScopedInstallGate(ScopedInstallGate&& other) noexcept : _state(std::exchange(other._state, nullptr)) {}
        ScopedInstallGate& operator=(ScopedInstallGate&&) = delete;

      private:
        ExternalFrameGenerationState* _state;
    };

    ScopedInstallGate AcquireInstallGate() { return ScopedInstallGate(*this); }

    void NoteSwapChainCreation()
    {
        std::lock_guard<std::recursive_mutex> gate(_gateMutex);
        std::lock_guard<std::mutex> lock(_mutex);
        _owner.NoteSwapChainCreation();
    }

    ClaimResult Report(const void* plugin, const char* name, const char* state, const char* text, const char* input,
                       float displayedFps, float baseFps, bool generating, uint64_t now)
    {
        if (plugin == nullptr)
            return ClaimResult::Busy;

        std::lock_guard<std::mutex> lock(_mutex);
        if (name == nullptr || *name == '\0')
        {
            if (!_owner.Release(plugin))
                return ClaimResult::Busy;
            _report = {};
            _reportedAt = 0;
            _ratioFilter.Reset();
            return ClaimResult::Accepted;
        }

        // Construct the report before acquiring ownership so allocation failure leaves ownership unchanged.
        const auto validRate = [](float rate) {
            return rate > 0.0f && rate <= (std::numeric_limits<float>::max)() && std::isfinite(rate) ? rate : 0.0f;
        };
        ExternalFrameGenerationReport report = { name,
                                                 state != nullptr ? state : "",
                                                 text != nullptr ? text : "",
                                                 input != nullptr ? input : "",
                                                 validRate(displayedFps),
                                                 validRate(baseFps),
                                                 generating };
        const auto claim = _owner.Claim(plugin);
        if (claim != ClaimResult::Accepted)
        {
            if (claim == ClaimResult::SwapChainStarted && !_owner.HasPlugin())
            {
                _report = {};
                _reportedAt = 0;
                _ratioFilter.Reset();
            }
            return claim;
        }

        if (!IsExternalFrameGenerationFresh(_reportedAt, now))
            _ratioFilter.Reset();
        _ratioFilter.Update(report.generating, report.displayedFps, report.baseFps);
        _report = std::move(report);
        _reportedAt = now;
        return ClaimResult::Accepted;
    }

    ExternalFrameGenerationActivity Activity(uint64_t now) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_report.generating || !IsExternalFrameGenerationFresh(_reportedAt, now))
            return {};
        return { true, _ratioFilter.Current() };
    }

    ExternalFrameGenerationReport Snapshot(uint64_t now) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto report = _report;
        if (!IsExternalFrameGenerationFresh(_reportedAt, now))
        {
            report.displayedFps = 0.0f;
            report.baseFps = 0.0f;
            if (report.generating)
            {
                report.generating = false;
                report.state = "Waiting";
                report.text.clear();
            }
        }
        return report;
    }

    bool HasOwner() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _owner.HasPlugin();
    }

    bool AllowsNativeFg() const { return !HasOwner(); }
    bool AllowsNativeGpuTimers() const { return !HasOwner(); }

    bool ReserveNative()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _owner.ReserveNative();
    }

  private:
    std::recursive_mutex _gateMutex;
    mutable std::mutex _mutex;
    ExternalFrameGenerationOwner _owner;
    ExternalFrameGenerationReport _report;
    uint64_t _reportedAt = 0;
    ExternalFrameGenerationRatioFilter _ratioFilter;
};

// Coordinates Anti-Lag 2 call-spot tracking and sleep-pacing suspension while an external frame-generation
// plugin is actively generating. Under Plugin API v6 the host does not receive per-present real/interpolated
// tags from the external presenter worker, so untyped generated presents corrupt amdxc64's Anti-Lag 2 pacing
// model. While a fresh external report says generating:
//   - On the game thread, transitions the Anti-Lag 2 driver state once to disabled (eMode = Off, maxFPS = 0)
//     if it was previously enabled, then skips subsequent Anti-Lag 2 Update calls (0 driver sleeps).
//   - Skips MarkEndOfFrameRendering and async frame-type updates while generating.
//   - Keeps CallSpot frame counters synchronized across suspend/resume so resuming never flips call spots
//     or double-sleeps.
//   - Never invokes Anti-Lag 2 driver updates from the presenter worker thread.
class AntiLag2ExternalFgPacingController
{
  public:
    enum class CallSpot : uint8_t
    {
        SleepCall = 0,
        SimulationStart = 1,
    };

    enum class UpdateAction : uint8_t
    {
        Skip = 0,          // Do not invoke AntiLag2::Update
        DisableDriver = 1, // Invoke AntiLag2::Update(ctx, false, 0) once on the game thread to clear eMode=On
        Pace = 2,          // Invoke AntiLag2::Update(ctx, updateEnabled, updateMaxFps) on the game thread
    };

    struct SleepDecision
    {
        UpdateAction action = UpdateAction::Skip;
        bool updateEnabled = false;
        unsigned int updateMaxFps = 0;
        bool logSuspendedOnce = false;
        bool logSuspendedTransition = false;
        bool logResumedTransition = false;
    };

    static constexpr uint64_t kCallSpotSwitchThreshold = 20;

    static bool CanLimitFps(bool desiredEnabled, bool externalFgGenerating)
    {
        return desiredEnabled && !externalFgGenerating;
    }

    static bool ShouldSuspendPacing(bool desiredEnabled, bool externalFgGenerating)
    {
        return desiredEnabled && externalFgGenerating;
    }

    static bool ShouldMarkEndOfFrame(bool externalFgGenerating) { return !externalFgGenerating; }

    static bool ShouldForwardAsyncFrameType(bool externalFgGenerating) { return !externalFgGenerating; }

    SleepDecision OnSleep(bool desiredEnabled, unsigned int desiredMaxFps, bool externalFgGenerating)
    {
        _lastSleepFramecount = _simulationFramecount;

        // Inputs that only sleep (OptiScaler's present markers) never send a simulation start to switch with.
        if (_simulationFramecount == 0)
            _currentCallSpot = CallSpot::SleepCall;

        if (_currentCallSpot == CallSpot::SleepCall)
            return EvaluatePacing(desiredEnabled, desiredMaxFps, externalFgGenerating);

        return {};
    }

    SleepDecision OnSimulationStart(bool desiredEnabled, unsigned int desiredMaxFps, bool externalFgGenerating)
    {
        ++_simulationFramecount;

        if (_lastSleepFramecount + kCallSpotSwitchThreshold < _simulationFramecount)
            _currentCallSpot = CallSpot::SimulationStart;
        else
            _currentCallSpot = CallSpot::SleepCall;

        if (_currentCallSpot == CallSpot::SimulationStart)
            return EvaluatePacing(desiredEnabled, desiredMaxFps, externalFgGenerating);

        return {};
    }

    // Presenter-thread observation hook: updates only the lock-free suspended indicator and NEVER invokes
    // Anti-Lag 2 driver updates or sleeps.
    void ObservePresenterState(bool desiredEnabled, bool externalFgGenerating)
    {
        _suspended.store(ShouldSuspendPacing(desiredEnabled, externalFgGenerating), std::memory_order_release);
    }

    bool IsSuspended() const { return _suspended.load(std::memory_order_acquire); }

    CallSpot CurrentCallSpot() const { return _currentCallSpot; }

    bool DriverActive() const { return _driverEnabled || _driverMaxFps != 0; }

    void Reset()
    {
        _lastSleepFramecount = 0;
        _simulationFramecount = 0;
        _currentCallSpot = CallSpot::SimulationStart;
        _driverEnabled = false;
        _driverMaxFps = 0;
        _wasSuspendedOnGameThread = false;
        _loggedSuspendedOnce = false;
        _suspended.store(false, std::memory_order_release);
    }

  private:
    SleepDecision EvaluatePacing(bool desiredEnabled, unsigned int desiredMaxFps, bool externalFgGenerating)
    {
        SleepDecision decision {};

        if (externalFgGenerating)
        {
            const bool nowSuspended = desiredEnabled;
            _suspended.store(nowSuspended, std::memory_order_release);

            if (nowSuspended && !_wasSuspendedOnGameThread)
            {
                _wasSuspendedOnGameThread = true;
                if (!_loggedSuspendedOnce)
                {
                    _loggedSuspendedOnce = true;
                    decision.logSuspendedOnce = true;
                }
                else
                {
                    decision.logSuspendedTransition = true;
                }
            }
            else if (!nowSuspended)
            {
                _wasSuspendedOnGameThread = false;
            }

            if (_driverEnabled || _driverMaxFps != 0)
            {
                _driverEnabled = false;
                _driverMaxFps = 0;
                decision.action = UpdateAction::DisableDriver;
                decision.updateEnabled = false;
                decision.updateMaxFps = 0;
            }
            else
            {
                decision.action = UpdateAction::Skip;
            }

            return decision;
        }

        _suspended.store(false, std::memory_order_release);
        if (_wasSuspendedOnGameThread)
        {
            _wasSuspendedOnGameThread = false;
            if (desiredEnabled)
                decision.logResumedTransition = true;
        }

        _driverEnabled = desiredEnabled;
        _driverMaxFps = desiredMaxFps;
        decision.action = UpdateAction::Pace;
        decision.updateEnabled = desiredEnabled;
        decision.updateMaxFps = desiredMaxFps;
        return decision;
    }

    uint64_t _lastSleepFramecount = 0;
    uint64_t _simulationFramecount = 0;
    CallSpot _currentCallSpot = CallSpot::SimulationStart;
    bool _driverEnabled = false;
    unsigned int _driverMaxFps = 0;
    bool _wasSuspendedOnGameThread = false;
    bool _loggedSuspendedOnce = false;
    std::atomic<bool> _suspended { false };
};
