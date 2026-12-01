#pragma once

// WrongGPU edition, plugin interface 8: what the WrongGPU page shows, from the plugins' ReportHomeStatus calls.
// Plain logic without ImGui or Windows, so wronggpu-edition-tests/home_page_test.cpp can test it.
//
// The page: a status bar (a state pill, then Upscaling, Ray Reconstruction and Frame generation), two cards
// (Upscaling, Frame generation) whose header chips come from the same reports, and a footer that says
// "Saved for this game" unless a plugin reported a failed save.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace wronggpu_home
{

// The values of OptiFrameGenSeverity (plugin_sdk/optiscaler_plugin.h)
enum Severity : uint32_t
{
    kAuto = 0,
    kOk = 1,
    kWarning = 2,
    kIdle = 3,
    kError = 4,
};

// The values of OptiHomeSlot
enum Slot : uint32_t
{
    kUpscaling = 0,
    kRayReconstruction = 1,
    kFrameGeneration = 2,
    kSaving = 3,
    kSlotCount = 4,
};

// The values of OptiSegmentState
enum SegmentState : uint32_t
{
    kSegmentNormal = 0,
    kSegmentRunning = 1,
    kSegmentLoading = 2,
    kSegmentPick = 3,
    kSegmentUnavailable = 4,
};

// A report older than this no longer shows (the plugins report from their card callbacks, every frame the page shows)
constexpr uint64_t kStaleMs = 2000;

// Worst first: an error outranks a warning, a warning outranks working, working outranks idle
inline int Rank(uint32_t severity)
{
    switch (severity)
    {
    case kError:
        return 3;
    case kWarning:
        return 2;
    case kOk:
        return 1;
    default:
        return 0;
    }
}

struct Entry
{
    std::string word;
    std::string value;
    uint32_t severity = kIdle;
    uint64_t at = 0;
    bool set = false;
};

class Board
{
  public:
    // False (nothing kept) for an unknown slot or severity. Auto counts as idle.
    bool Report(uint32_t slot, const char* word, const char* value, uint32_t severity, uint64_t now)
    {
        if (slot >= kSlotCount || severity > kError)
            return false;

        Entry& e = _slots[slot];
        e.word = word != nullptr ? word : "";
        e.value = value != nullptr ? value : "";
        e.severity = severity == kAuto ? kIdle : severity;
        e.at = now;
        e.set = true;
        return true;
    }

    // The saving state never expires; the others do after kStaleMs
    bool Fresh(uint32_t slot, uint64_t now) const
    {
        if (slot >= kSlotCount || !_slots[slot].set)
            return false;
        return slot == kSaving || now - _slots[slot].at <= kStaleMs;
    }

    const Entry& Get(uint32_t slot) const { return _slots[slot < kSlotCount ? slot : 0]; }

  private:
    std::array<Entry, kSlotCount> _slots {};
};

struct BarItem
{
    const char* label = "";
    std::string value;
    uint32_t severity = kIdle;
};

struct Chip
{
    std::string word;
    uint32_t severity = kIdle;
};

struct View
{
    std::string pillWord = "Idle";
    uint32_t pillSeverity = kIdle;
    std::array<BarItem, 3> bar {};   // Upscaling, Ray Reconstruction, Frame generation
    Chip upscaling;                  // the Upscaling card's chip
    Chip frameGeneration;            // the Frame generation card's chip
    bool rayReconstructionUpscales = false;
    bool saved = true;               // footer: "Saved for this game"
    std::string saveNote;            // footer while !saved: "Not saved: <saveNote>"
};

inline View Describe(const Board& board, uint64_t now)
{
    View v;

    // What a slot shows when no fresh report exists (its plugin isn't loaded, or it hasn't drawn yet)
    const auto entry = [&](uint32_t slot, const char* word, const char* value)
    {
        Entry e;
        if (board.Fresh(slot, now))
            return board.Get(slot);
        e.word = word;
        e.value = value;
        e.severity = kIdle;
        return e;
    };

    const Entry up = entry(kUpscaling, "Waiting", "waiting");
    const Entry rr = entry(kRayReconstruction, "Not used", "not used");
    const Entry fg = entry(kFrameGeneration, "Off", "off");

    // While ray reconstruction runs, it is what upscales the game
    v.rayReconstructionUpscales = board.Fresh(kRayReconstruction, now) && rr.severity == kOk;

    if (v.rayReconstructionUpscales)
    {
        v.bar[0] = { "Upscaling", "by Ray Reconstruction", kOk };
        v.upscaling = { "Ray Reconstruction", kOk };
    }
    else
    {
        v.bar[0] = { "Upscaling", up.value, up.severity };
        v.upscaling = { up.word, up.severity };
    }

    v.bar[1] = { "Ray Reconstruction", rr.value, rr.severity };
    v.bar[2] = { "Frame generation", fg.value, fg.severity };
    v.frameGeneration = { fg.word, fg.severity };

    // The pill: a problem anywhere wins, then the first thing to look at, then working, else idle
    const std::array<const std::string*, 3> words = { &v.upscaling.word, &rr.word, &fg.word };

    int worst = -1;
    for (size_t i = 0; i < v.bar.size(); i++)
    {
        const int rank = Rank(v.bar[i].severity);
        if (rank > worst)
        {
            worst = rank;
            v.pillSeverity = v.bar[i].severity;
            v.pillWord = *words[i];
        }
    }

    switch (v.pillSeverity)
    {
    case kError:
        v.pillWord = "Problem";
        break;
    case kOk:
        v.pillWord = "Working";
        break;
    case kWarning:
        if (v.pillWord.empty())
            v.pillWord = "Attention";
        break;
    default:
        v.pillWord = "Idle";
        v.pillSeverity = kIdle;
        break;
    }

    if (board.Fresh(kSaving, now) && board.Get(kSaving).severity == kError)
    {
        v.saved = false;
        v.saveNote = board.Get(kSaving).value;
    }

    return v;
}

// A version box entry ("WrongGPU Model K##3.1.0") is the named one ("WrongGPU Model K") when the text before "##"
// is equal
inline bool EntryNameMatches(const char* listed, const char* name)
{
    if (listed == nullptr || name == nullptr || name[0] == '\0')
        return false;

    const char* hidden = std::strstr(listed, "##");
    const size_t shown = hidden != nullptr ? (size_t) (hidden - listed) : std::strlen(listed);
    return std::strlen(name) == shown && std::strncmp(listed, name, shown) == 0;
}

// Segmented: a click on `clicked` selects it when it is another item and it can be picked
inline bool AcceptSegmentClick(int32_t current, int32_t clicked, int32_t count, uint32_t clickedState)
{
    return clicked >= 0 && clicked < count && clicked != current && clickedState != kSegmentUnavailable;
}

// The cards sit side by side when both fit (each at least 280 px at menu scale 1), else one above the other
inline bool CardsSideBySide(float availableWidth, float menuScale)
{
    return availableWidth >= 2.0f * 280.0f * menuScale;
}

// The sidebar's SR and FG rows: the forms of a row's text to try, longest first. The host shows the first that fits
// and, when none does, cuts the last one with "..."; any shorter form gets the full text as a tooltip. After the
// full text:
//   "WrongGPU Model M (2.00)" with the page's "Model M Fast": "Model M (2.00)", "Model M Fast", "M Fast", "Model M", "M"
//   "WrongGPU 4x Precise": "4x Precise", "4x"
// pageValue is the Upscaling value of the page's status bar; it is used only when it names the row's model.
inline std::vector<std::string> SidebarForms(const std::string& full, const std::string& pageValue = {})
{
    std::vector<std::string> forms;
    const auto add = [&](std::string s)
    {
        while (!s.empty() && s.back() == ' ')
            s.pop_back();
        if (!s.empty() && std::find(forms.begin(), forms.end(), s) == forms.end())
            forms.push_back(std::move(s));
    };
    const auto withoutModelWord = [](std::string s)
    {
        if (s.rfind("Model ", 0) == 0)
            s.erase(0, 6);
        return s;
    };

    add(full);

    std::string named = full;
    if (named.rfind("WrongGPU ", 0) == 0)
        named.erase(0, 9);
    add(named);

    // The size ratio OptiScaler adds after the name, " (2.00)": digits and a dot only
    std::string bare = named;
    if (const size_t open = bare.rfind(" ("); open != std::string::npos && bare.size() > open + 3 && bare.back() == ')')
    {
        const std::string inside = bare.substr(open + 2, bare.size() - open - 3);
        if (inside.find_first_not_of("0123456789.") == std::string::npos)
            bare.erase(open);
    }

    // The page names the same model with its mode ("Model M" and "Model M Fast")
    if (bare.rfind("Model ", 0) == 0 && pageValue.size() > bare.size() && pageValue.rfind(bare + " ", 0) == 0)
    {
        add(pageValue);
        add(withoutModelWord(pageValue));
    }

    add(bare);
    add(withoutModelWord(bare));

    // Last, the first word alone ("4x")
    if (!forms.empty())
        if (const std::string last = forms.back(); last.find(' ') != std::string::npos)
            add(last.substr(0, last.find(' ')));

    return forms;
}

} // namespace wronggpu_home
