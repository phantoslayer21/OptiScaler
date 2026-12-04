#pragma once

// WrongGPU edition, plugin interface 7: is the host's overlay layer (menu, sidebar, FPS overlay, notifications)
// visible to the player, and what the menu key does about it. When an external FG plugin shows the images itself
// (for example through the hardware flip queue), the host's Present output is never seen; a menu opened there would be
// invisible and still take the mouse and keyboard. No D3D and no OptiScaler state here, so
// wronggpu-edition-tests/overlay_layer_test.cpp tests it on its own. Callers serialize access.

#include <cctype>
#include <cstdint>
#include <string>

namespace WrongGpuOverlay
{

enum class Visibility : uint32_t
{
    HostPresent = 0, // OptiOverlay_HostPresent
    Shown = 1,       // OptiOverlay_Shown
    Hidden = 2,      // OptiOverlay_Hidden
};

// A Shown report counts for this long.
constexpr uint64_t kShownFreshMs = 250;
// ... and after that, to keep an open menu, until this many overlay frames of one path ran without a new one. The
// menu's render tick is an overlay frame on two paths: the plugin's RenderOverlayLayer (layer frames) and OptiScaler's
// own wrapped Present (host frames); a frame can run both, in either order, and the plugin confirms after its layer
// frame. A healthy presenter leaves at most 1 frame of each path unconfirmed; a game stall (a model switch, a shader
// compile) runs no frame at all, so the first frames after it are not missed ones. Each path counts on its own, so a
// presenter that died while OptiScaler's Present keeps running still closes the menu (host frames), as does one that
// draws the layer and never confirms it (layer frames). The menu key opens the menu only on a fresh confirmation.
constexpr uint32_t kShownMissedFrames = 2;
// One refusal line per reason, then at most one per this interval.
constexpr uint64_t kRefusalLogIntervalMs = 5000;

struct Decision
{
    bool visible = true;
    std::string reason;   // why not, when !visible or !openable
    bool openable = true; // the menu key may open the menu (false: an open menu stays, a closed one is not opened)
};

// A version 6 FG status (WrongGPU sends "Generating 4x, preset C, HWFQ") names the hardware flip queue.
inline bool NamesHardwareFlipQueue(const std::string& text)
{
    std::string lower;
    lower.reserve(text.size());
    for (char c : text)
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));

    if (lower.find("hardware flip queue") != std::string::npos)
        return true;

    for (size_t at = lower.find("hwfq"); at != std::string::npos; at = lower.find("hwfq", at + 1))
    {
        const bool startOk = at == 0 || !std::isalnum(static_cast<unsigned char>(lower[at - 1]));
        const bool endOk = at + 4 >= lower.size() || !std::isalnum(static_cast<unsigned char>(lower[at + 4]));
        if (startOk && endOk)
            return true;
    }
    return false;
}

class Gate
{
  public:
    // A version 7 report of the FG owner (ReportOverlayVisibility). From then on version 6 reports no longer decide.
    void Report(uint32_t visibility, const char* reason, uint64_t nowMs)
    {
        _v7 = true;
        _visibility = visibility <= static_cast<uint32_t>(Visibility::Hidden) ? static_cast<Visibility>(visibility)
                                                                              : Visibility::Hidden;
        _reason = reason != nullptr ? reason : "";
        if (visibility > static_cast<uint32_t>(Visibility::Hidden) && _reason.empty())
            _reason = "the plugin reported an unknown overlay state";
        if (_visibility == Visibility::Shown)
        {
            _shownAt = nowMs;
            _layerFramesSinceShown = 0;
            _hostFramesSinceShown = 0;
        }
    }

    // Every overlay frame (the menu's render tick), before Evaluate: layerFrame when it runs in the plugin's
    // RenderOverlayLayer (MenuCommon::_overlayLayerFrame), else OptiScaler's own Present.
    void NoteOverlayFrame(bool layerFrame)
    {
        uint32_t& frames = layerFrame ? _layerFramesSinceShown : _hostFramesSinceShown;
        if (frames < UINT32_MAX)
            ++frames;
    }

    // Every version 6 FG report of the owner (ReportFrameGeneration). A plugin before version 7 cannot draw the layer;
    // while its last generating report named the hardware flip queue, its images do not go through the host's Present.
    // Real-only and waiting reports keep the last presenter (the presenter does not change while the game is paused).
    void NoteFrameGenerationReport(bool generating, const std::string& state, const std::string& text)
    {
        if (generating)
            _v6HardwareFlipQueue = NamesHardwareFlipQueue(text) || NamesHardwareFlipQueue(state);
    }

    // The owner released the FG output (or there is none).
    void Reset() { *this = Gate(); }

    Decision Evaluate(bool externalOwner, uint64_t nowMs) const
    {
        if (!externalOwner)
            return {};

        if (_v7)
        {
            switch (_visibility)
            {
            case Visibility::HostPresent:
                return {};
            case Visibility::Shown:
            {
                // Fresh: visible. Stale but neither path has missed a confirmation yet: the overlay runs again after a
                // stall and the presenter confirms right after its layer frame (beta 2 RC4, live L8: a 352 ms model
                // switch stall closed the open menu), so an open menu stays; the key does not open it on that.
                static const char* const kStale = "the frame generation presenter has not confirmed in the last "
                                                  "250 ms that it shows OptiScaler's overlay";
                if (_shownAt != 0 && nowMs >= _shownAt && nowMs - _shownAt <= kShownFreshMs)
                    return {};
                if (_shownAt != 0 && _layerFramesSinceShown < kShownMissedFrames &&
                    _hostFramesSinceShown < kShownMissedFrames)
                    return { true, kStale, false };
                return { false, kStale };
            }
            default:
                return { false, _reason.empty() ? std::string("the frame generation presenter cannot show OptiScaler's "
                                                              "overlay")
                                                : _reason };
            }
        }

        if (_v6HardwareFlipQueue)
            return { false, "WrongGPU HWFQ owns the screen and this WrongGPU version cannot show OptiScaler's overlay "
                            "there (plugin interface 6)" };

        return {};
    }

  private:
    bool _v7 = false;
    Visibility _visibility = Visibility::HostPresent;
    std::string _reason;
    uint64_t _shownAt = 0;
    uint32_t _layerFramesSinceShown = 0;
    uint32_t _hostFramesSinceShown = 0;
    bool _v6HardwareFlipQueue = false;
};

// One render tick of the menu: the menu key toggles it, but it opens only while the layer is visible, and an open
// menu closes when the layer stops being visible (an open menu blocks mouse, keyboard and cursor input).
struct MenuTick
{
    bool visible = false; // the menu after this tick
    bool refused = false; // the menu key asked to open it and the layer is not visible
    bool closed = false;  // it was open and closed because the layer stopped being visible
};

inline MenuTick ApplyMenuTick(bool visible, bool menuKey, const Decision& decision)
{
    if (menuKey)
    {
        if (visible)
            return { false, false, false };
        if (!decision.visible || !decision.openable)
            return { false, true, false };
        return { true, false, false };
    }

    if (visible && !decision.visible)
        return { false, false, true };

    return { visible, false, false };
}

// Rate limit for the refusal line.
class RefusalLog
{
  public:
    bool Should(const std::string& reason, uint64_t nowMs)
    {
        if (reason != _lastReason || _lastAt == 0 || nowMs < _lastAt || nowMs - _lastAt >= kRefusalLogIntervalMs)
        {
            _lastReason = reason;
            _lastAt = nowMs == 0 ? 1 : nowMs;
            return true;
        }
        return false;
    }

  private:
    std::string _lastReason;
    uint64_t _lastAt = 0;
};

} // namespace WrongGpuOverlay
