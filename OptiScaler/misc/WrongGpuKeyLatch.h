#pragma once

// WrongGPU edition: a key release stays until the shortcut check takes it. OptiInput's Released flag lives for one
// input frame (EndFrame clears it), and the shortcut check reads it near the start of that frame. Key events are
// delivered by the game's own thread at any time, so a key-up that lands after this frame's check and before its
// EndFrame was cleared unseen. On the overlay layer path (plugin interface 7, one input frame per game frame, right
// after the plugin's present) the menu key never opened the menu in the live HWFQ runs. No D3D and no OptiScaler state
// here, so wronggpu-edition-tests/menu_key_latch_test.cpp tests it on its own. Callers serialize access.

#include <array>
#include <cstdint>

namespace WrongGpuInput
{

class ReleaseLatch
{
  public:
    // A key went up (down -> up) during input frame `frame`.
    void NoteRelease(int vk, uint64_t frame)
    {
        if (vk > 0 && vk < 256)
            _at[static_cast<size_t>(vk)] = frame + 1;
    }

    // The shortcut check of input frame `frame`: was `vk` released since the last check took it? A release noted in an
    // earlier frame came after that frame's check; *lateFrames says by how many frames.
    bool Consume(int vk, uint64_t frame, uint64_t* lateFrames = nullptr)
    {
        if (vk <= 0 || vk >= 256)
            return false;

        const uint64_t at = _at[static_cast<size_t>(vk)];
        if (at == 0)
            return false;

        _at[static_cast<size_t>(vk)] = 0;
        if (lateFrames != nullptr)
            *lateFrames = frame + 1 > at ? frame + 1 - at : 0;
        return true;
    }

    // Menu opened (its key events are the menu's) or input reset
    void Clear() { _at = {}; }

  private:
    std::array<uint64_t, 256> _at {}; // 0: none, else the frame of the release + 1
};

} // namespace WrongGpuInput
