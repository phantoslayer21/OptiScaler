#include "pch.h"

#include "WrongGpuPage.h"

#include <imgui/imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace wronggpu_page
{
namespace
{

// The WrongGPU brand's colours (the Black Box palette), mapped like every menu colour for the HDR menu
namespace palette
{
constexpr ImVec4 Ink(0.055f, 0.055f, 0.063f, 1.0f);
constexpr ImVec4 Graphite(0.102f, 0.102f, 0.118f, 1.0f);
constexpr ImVec4 Steel(0.165f, 0.165f, 0.188f, 1.0f);
constexpr ImVec4 Fog(0.604f, 0.604f, 0.639f, 1.0f);
constexpr ImVec4 Bone(0.949f, 0.941f, 0.929f, 1.0f);
constexpr ImVec4 Signal(0.992f, 0.275f, 0.235f, 1.0f);
constexpr ImVec4 Ok(0.298f, 0.765f, 0.541f, 1.0f);
constexpr ImVec4 Warn(0.949f, 0.694f, 0.235f, 1.0f);
constexpr ImVec4 Dim(0.33f, 0.33f, 0.36f, 1.0f);
constexpr ImVec4 RunningTag(0.11f, 0.48f, 0.31f, 1.0f);
} // namespace palette

ImVec4 Mapped(const ImVec4& c, ColorMapFn map) { return map != nullptr ? map(c) : c; }
ImU32 Col(const ImVec4& c, ColorMapFn map) { return ImGui::GetColorU32(Mapped(c, map)); }
ImVec4 WithAlpha(ImVec4 c, float a)
{
    c.w = a;
    return c;
}

ImVec4 SeverityColor(uint32_t severity)
{
    switch (severity)
    {
    case wronggpu_home::kOk:
        return palette::Ok;
    case wronggpu_home::kWarning:
        return palette::Warn;
    case wronggpu_home::kError:
        return palette::Signal;
    default:
        return palette::Fog;
    }
}

// A status bar value: a problem in Signal, attention in amber, idle in grey, working in Bone
ImVec4 ValueColor(uint32_t severity)
{
    switch (severity)
    {
    case wronggpu_home::kWarning:
        return palette::Warn;
    case wronggpu_home::kError:
        return palette::Signal;
    case wronggpu_home::kIdle:
        return palette::Fog;
    default:
        return palette::Bone;
    }
}

ImVec2 TextSizeAt(float size, const char* text, const char* end = nullptr)
{
    return ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text, end);
}

std::string Upper(const char* text)
{
    std::string s = text != nullptr ? text : "";
    for (char& c : s)
        c = (char) std::toupper((unsigned char) c);
    return s;
}

ImVec2 BadgeSize(const std::string& upper, float scale, float textScale)
{
    const ImVec2 t = TextSizeAt(std::round(ImGui::GetFontSize() * textScale), upper.c_str());
    return ImVec2(t.x + 14.0f * scale, t.y + 4.0f * scale);
}

const char* SegmentTag(uint32_t state)
{
    switch (state)
    {
    case wronggpu_home::kSegmentRunning:
        return "RUNNING";
    case wronggpu_home::kSegmentLoading:
        return "LOADING";
    case wronggpu_home::kSegmentPick:
        return "YOUR PICK";
    case wronggpu_home::kSegmentUnavailable:
        return "NOT SET UP";
    default:
        return nullptr;
    }
}

void DashedRect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float scale)
{
    const float dash = 4.0f * scale, gap = 3.0f * scale, w = 1.2f * scale;
    for (float x = a.x; x < b.x; x += dash + gap)
    {
        dl->AddLine(ImVec2(x, a.y), ImVec2(std::min(x + dash, b.x), a.y), col, w);
        dl->AddLine(ImVec2(x, b.y - 1.0f), ImVec2(std::min(x + dash, b.x), b.y - 1.0f), col, w);
    }
    for (float y = a.y; y < b.y; y += dash + gap)
    {
        dl->AddLine(ImVec2(a.x, y), ImVec2(a.x, std::min(y + dash, b.y)), col, w);
        dl->AddLine(ImVec2(b.x - 1.0f, y), ImVec2(b.x - 1.0f, std::min(y + dash, b.y)), col, w);
    }
}

void PushCardStyle(const Ctx& ctx)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Mapped(palette::Graphite, ctx.map));
    ImGui::PushStyleColor(ImGuiCol_Border, Mapped(palette::Steel, ctx.map));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 5.0f * ctx.scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * ctx.scale, 10.0f * ctx.scale));
}

void PopCardStyle()
{
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

constexpr ImGuiChildFlags kCardFlags =
    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding;
constexpr ImGuiWindowFlags kCardWindowFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

// The bar on top: the state pill, then one entry per slot (label over value)
void DrawStatusBar(const Ctx& ctx, const wronggpu_home::View& v)
{
    const float sc = ctx.scale;
    PushCardStyle(ctx);
    ImGui::BeginChild("##WrongGpuStatusBar", ImVec2(0.0f, 0.0f), kCardFlags, kCardWindowFlags);

    const float twoLines = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetTextLineHeight();
    const float y0 = ImGui::GetCursorPosY();
    const ImVec2 pill = BadgeSize(Upper(v.pillWord.c_str()), sc, 0.9f);
    ImGui::SetCursorPosY(y0 + std::max(0.0f, (twoLines - pill.y) * 0.5f));
    ImGui::Indent(6.0f * sc);
    Badge(ctx, v.pillWord.c_str(), v.pillSeverity, 0.9f);
    ImGui::Unindent(6.0f * sc);

    const float gap = 18.0f * sc;
    float rowY = y0;
    for (const auto& item : v.bar)
    {
        const float w = std::max(ImGui::CalcTextSize(item.label).x, ImGui::CalcTextSize(item.value.c_str()).x);
        ImGui::SameLine(0.0f, gap);
        if (ImGui::GetContentRegionAvail().x < w)
        {
            ImGui::NewLine(); // narrow menu: the entry goes to the next row
            rowY = ImGui::GetCursorPosY();
        }
        else
        {
            ImGui::SetCursorPosY(rowY);
        }
        ImGui::BeginGroup();
        ImGui::TextColored(Mapped(palette::Fog, ctx.map), "%s", item.label);
        ImGui::TextColored(Mapped(ValueColor(item.severity), ctx.map), "%s", item.value.c_str());
        ImGui::EndGroup();
    }

    ImGui::EndChild();

    // The bar's left edge in the page's state colour
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRectFilled(mn, ImVec2(mn.x + 4.0f * sc, mx.y), Col(SeverityColor(v.pillSeverity), ctx.map),
                                              5.0f * sc, ImDrawFlags_RoundCornersLeft);
    PopCardStyle();
}

// One card: its title and state chip, the plugins' content, then its Advanced drawer
void DrawCard(const Ctx& ctx, uint32_t card, const wronggpu_home::Chip& chip, const CardSource& cards,
              const PageOptions& options)
{
    const float sc = ctx.scale;
    const bool upscaling = card == wronggpu_home::kUpscaling;

    PushCardStyle(ctx);
    ImGui::BeginChild(upscaling ? "##WrongGpuUpscalingCard" : "##WrongGpuFrameGenerationCard", ImVec2(0.0f, 0.0f),
                      kCardFlags, kCardWindowFlags);

    // Title on the left, chip on the right
    const float x0 = ImGui::GetCursorPosX();
    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::TextColored(Mapped(palette::Bone, ctx.map), "%s", upscaling ? "UPSCALING" : "FRAME GENERATION");
    const ImVec2 chipSize = BadgeSize(Upper(chip.word.c_str()), sc, 0.8f);
    ImGui::SameLine(std::max(x0 + avail - chipSize.x, ImGui::GetCursorPosX() + 8.0f * sc));
    Badge(ctx, chip.word.c_str(), chip.severity);
    ImGui::Spacing();

    ImGui::PushStyleColor(ImGuiCol_Text, Mapped(palette::Bone, ctx.map));
    const bool any = cards.hasContent != nullptr && cards.hasContent(card, cards.user);
    if (any && cards.draw != nullptr)
        cards.draw(card, false, cards.user);
    else
        ImGui::TextColored(Mapped(palette::Fog, ctx.map), "%s",
                           upscaling ? "WrongGPU's upscaler isn't loaded in this game."
                                     : "WrongGPU's frame generation isn't loaded in this game.");

    if (cards.hasAdvanced != nullptr && cards.hasAdvanced(card, cards.user))
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Separator, Mapped(palette::Steel, ctx.map));
        ImGui::Separator();
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, Mapped(palette::Fog, ctx.map));
        if (options.openAdvanced)
            ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        const bool open =
            ImGui::TreeNodeEx("Advanced", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_NoTreePushOnOpen);
        ImGui::PopStyleColor(2);
        if (open && cards.draw != nullptr)
            cards.draw(card, true, cards.user);
    }
    ImGui::PopStyleColor();

    ImGui::EndChild();
    PopCardStyle();
}

std::string SaveText(const wronggpu_home::View& view)
{
    if (view.saved)
        return "Saved for this game";
    const std::string& note = view.saveNote;
    return "Not saved: " + (note.size() <= 48 ? note : note.substr(0, 45) + "...");
}

} // namespace

// Widgets ---------------------------------------------------------------------------------------------------------------

void Badge(const Ctx& ctx, const char* text, uint32_t severity, float textScale)
{
    const std::string upper = Upper(text);
    const ImVec2 size = BadgeSize(upper, ctx.scale, textScale);
    const float line = ImGui::GetTextLineHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos() + ImVec2(0.0f, std::max(0.0f, (line - size.y) * 0.5f));
    const ImVec4 color = SeverityColor(severity);
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + size, Col(WithAlpha(color, 0.16f), ctx.map), 3.0f * ctx.scale);
    dl->AddText(ImGui::GetFont(), std::round(ImGui::GetFontSize() * textScale),
                p + ImVec2(7.0f * ctx.scale, 2.0f * ctx.scale), Col(color, ctx.map), upper.c_str());
    ImGui::Dummy(ImVec2(size.x, std::max(size.y, line)));
}

bool Segmented(const Ctx& ctx, const char* id, int32_t* current, const char* const* items, const uint32_t* states,
               int32_t itemCount)
{
    if (id == nullptr || current == nullptr || items == nullptr || itemCount <= 0 || itemCount > 16)
        return false;

    using namespace palette;
    const ColorMapFn map = ctx.map;
    const float sc = ctx.scale;
    const float gap = 2.0f * sc, outer = 2.0f * sc;
    const float h = ImGui::GetFrameHeight();
    const float tagSize = std::round(ImGui::GetFontSize() * 0.68f);

    // The row's width at a padding; a row wider than the space left gets less padding (down to 4 px x scale)
    float padX = 9.0f * sc, tagGap = 6.0f * sc;
    float widths[16] {};
    float total = 0.0f;
    const auto measure = [&]()
    {
        total = outer * 2.0f + gap * (float) (itemCount - 1);
        for (int32_t i = 0; i < itemCount; i++)
        {
            const char* label = items[i] != nullptr ? items[i] : "";
            const char* tag = SegmentTag(states != nullptr ? states[i] : 0);
            widths[i] = ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * padX +
                        (tag != nullptr ? TextSizeAt(tagSize, tag).x + tagGap : 0.0f);
            total += widths[i];
        }
    };
    measure();
    const float avail = ImGui::GetContentRegionAvail().x;
    if (total > avail && avail > 0.0f)
    {
        padX = std::max(4.0f * sc, padX - (total - avail) / (2.0f * (float) itemCount));
        tagGap = 4.0f * sc;
        measure();
    }

    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 size(total, h + outer * 2.0f);
    const bool pressed = ImGui::InvisibleButton("##segmented", size);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    auto* dl = ImGui::GetWindowDrawList();
    const float rounding = 5.0f * sc;

    dl->AddRectFilled(p0, p0 + size, Col(Ink, map), rounding);
    dl->AddRect(p0, p0 + size, Col(Steel, map), rounding);

    int32_t clicked = -1;
    float x = p0.x + outer;
    for (int32_t i = 0; i < itemCount; i++)
    {
        const char* label = items[i] != nullptr ? items[i] : "";
        const uint32_t state = states != nullptr ? states[i] : 0;
        const char* tag = SegmentTag(state);
        const ImVec2 a(x, p0.y + outer), b(x + widths[i], p0.y + outer + h);
        const bool itemHovered = hovered && mouse.x >= a.x && mouse.x < b.x;
        const bool selected = i == *current || state == wronggpu_home::kSegmentRunning;

        if (pressed && itemHovered)
            clicked = i;

        ImVec4 text = Fog, tagColor = Fog;
        if (selected)
        {
            dl->AddRectFilled(a, b, Col(Bone, map), rounding - 1.0f);
            text = Ink;
            tagColor = RunningTag;
        }
        else if (state == wronggpu_home::kSegmentUnavailable)
        {
            text = Dim;
            tagColor = Dim;
        }
        else
        {
            if (itemHovered && !ctx.disabled)
                dl->AddRectFilled(a, b, Col(Steel, map), rounding - 1.0f);
            if (itemHovered)
                text = Bone;
            if (state == wronggpu_home::kSegmentLoading)
            {
                dl->AddRect(a, b, Col(Warn, map), rounding - 1.0f, 0, 1.5f * sc);
                text = Bone;
                tagColor = Warn;
            }
            else if (state == wronggpu_home::kSegmentPick)
            {
                DashedRect(dl, a, b, Col(Fog, map), sc);
                text = Bone;
            }
        }

        const char* end = ImGui::FindRenderedTextEnd(label);
        const float labelW = ImGui::CalcTextSize(label, end).x;
        dl->AddText(ImVec2(a.x + padX, a.y + (h - ImGui::GetTextLineHeight()) * 0.5f), Col(text, map), label, end);
        if (tag != nullptr)
            dl->AddText(ImGui::GetFont(), tagSize, ImVec2(a.x + padX + labelW + tagGap, a.y + (h - tagSize) * 0.5f),
                        Col(tagColor, map), tag);

        x = b.x + gap;
    }

    bool changed = false;
    if (clicked >= 0 &&
        wronggpu_home::AcceptSegmentClick(*current, clicked, itemCount, states != nullptr ? states[clicked] : 0))
    {
        *current = clicked;
        changed = true;
    }

    ImGui::PopID();
    return changed;
}

bool Toggle(const Ctx& ctx, const char* label, bool* value)
{
    if (label == nullptr || value == nullptr)
        return false;

    using namespace palette;
    const float sc = ctx.scale;
    const float h = ImGui::GetFrameHeight();
    const float th = 18.0f * sc, tw = 34.0f * sc;
    const char* end = ImGui::FindRenderedTextEnd(label);
    const float lw = ImGui::CalcTextSize(label, end).x;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();

    const bool pressed = ImGui::InvisibleButton(label, ImVec2(tw + (lw > 0.0f ? 8.0f * sc + lw : 0.0f), h));
    if (pressed)
        *value = !*value;

    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 t0(p0.x, p0.y + (h - th) * 0.5f);
    dl->AddRectFilled(t0, t0 + ImVec2(tw, th), Col(*value ? Ok : Steel, ctx.map), th * 0.5f);
    const float r = th * 0.5f - 2.0f * sc;
    dl->AddCircleFilled(ImVec2(*value ? t0.x + tw - th * 0.5f : t0.x + th * 0.5f, t0.y + th * 0.5f), r,
                        Col(*value ? Ink : Fog, ctx.map));
    if (lw > 0.0f)
        dl->AddText(ImVec2(p0.x + tw + 8.0f * sc, p0.y + (h - ImGui::GetTextLineHeight()) * 0.5f), Col(Bone, ctx.map),
                    label, end);

    return pressed;
}

bool PrimaryButton(const Ctx& ctx, const char* label)
{
    if (label == nullptr)
        return false;

    ImGui::PushStyleColor(ImGuiCol_Button, Mapped(palette::Signal, ctx.map));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Mapped(ImVec4(1.0f, 0.40f, 0.35f, 1.0f), ctx.map));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Mapped(ImVec4(0.80f, 0.18f, 0.14f, 1.0f), ctx.map));
    ImGui::PushStyleColor(ImGuiCol_Text, Mapped(palette::Ink, ctx.map));
    const bool pressed = ImGui::Button(label);
    ImGui::PopStyleColor(4);
    return pressed;
}

void Heading(const Ctx& ctx, const char* text, float scale, const char* note)
{
    if (text == nullptr)
        return;

    const float body = ImGui::GetFontSize();
    const float big = std::round(body * std::clamp(scale, 1.0f, 3.0f));
    const bool hasNote = note != nullptr && note[0] != '\0';
    const ImVec2 bigSize = TextSizeAt(big, text);
    const ImVec2 noteSize = hasNote ? TextSizeAt(body, note) : ImVec2(0.0f, 0.0f);
    const float gap = hasNote ? 6.0f * ctx.scale : 0.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();

    auto* dl = ImGui::GetWindowDrawList();
    dl->AddText(ImGui::GetFont(), big, p0, Col(palette::Bone, ctx.map), text);
    if (hasNote)
    {
        // On the big text's baseline
        const float bigAscent = ImGui::GetFont()->GetFontBaked(big)->Ascent;
        const float noteAscent = ImGui::GetFont()->GetFontBaked(body)->Ascent;
        dl->AddText(ImGui::GetFont(), body, ImVec2(p0.x + bigSize.x + gap, p0.y + bigAscent - noteAscent),
                    Col(palette::Fog, ctx.map), note);
    }

    ImGui::Dummy(ImVec2(bigSize.x + gap + noteSize.x, bigSize.y));
}

void ProgressIndeterminate(const Ctx& ctx)
{
    const float sc = ctx.scale;
    const float w = std::max(ImGui::GetContentRegionAvail().x, 40.0f * sc), h = 6.0f * sc;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(w, h));

    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p0 + ImVec2(w, h), Col(WithAlpha(palette::Warn, 0.18f), ctx.map), h * 0.5f);
    dl->PushClipRect(p0, p0 + ImVec2(w, h), true);
    const float stripe = 10.0f * sc;
    const float offset = std::fmod((float) ImGui::GetTime() * 30.0f * sc, stripe * 2.0f);
    for (float x = p0.x - stripe * 2.0f + offset; x < p0.x + w + stripe; x += stripe * 2.0f)
    {
        dl->AddQuadFilled(ImVec2(x, p0.y + h), ImVec2(x + h, p0.y), ImVec2(x + h + stripe, p0.y),
                          ImVec2(x + stripe, p0.y + h), Col(WithAlpha(palette::Warn, 0.85f), ctx.map));
    }
    dl->PopClipRect();
}

void LockedValue(const Ctx& ctx, const char* value, const char* note)
{
    if (value == nullptr)
        return;

    using namespace palette;
    const float sc = ctx.scale;
    const float h = ImGui::GetFrameHeight();
    const float padX = 8.0f * sc, lockW = 9.0f * sc, lockGap = 6.0f * sc;
    const float vw = ImGui::CalcTextSize(value).x;
    const float w = padX + lockW + lockGap + vw + padX;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(w, h));

    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p0 + ImVec2(w, h), Col(Steel, ctx.map), 4.0f * sc);

    // A padlock: the body, then the shackle
    const float lx = p0.x + padX;
    const float by = p0.y + h * 0.48f;
    dl->AddRectFilled(ImVec2(lx, by), ImVec2(lx + lockW, by + lockW * 0.72f), Col(Bone, ctx.map), 1.5f * sc);
    dl->PathArcTo(ImVec2(lx + lockW * 0.5f, by), lockW * 0.32f, IM_PI, 2.0f * IM_PI, 10);
    dl->PathStroke(Col(Bone, ctx.map), 0, 1.6f * sc);
    dl->AddText(ImVec2(lx + lockW + lockGap, p0.y + (h - ImGui::GetTextLineHeight()) * 0.5f), Col(Bone, ctx.map), value);

    if (note != nullptr && note[0] != '\0')
    {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, Mapped(Fog, ctx.map));
        ImGui::TextWrapped("%s", note);
        ImGui::PopStyleColor();
    }
}

void Step(const Ctx& ctx, int32_t number, const char* text)
{
    if (text == nullptr)
        return;

    const float x0 = ImGui::GetCursorPosX();
    char digits[16];
    std::snprintf(digits, sizeof(digits), "%d", number);
    ImGui::TextColored(Mapped(palette::Signal, ctx.map), "%s", digits);
    ImGui::SameLine(x0 + 20.0f * ctx.scale);
    ImGui::PushStyleColor(ImGuiCol_Text, Mapped(palette::Bone, ctx.map));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// The page -------------------------------------------------------------------------------------------------------------

void DrawPage(const Ctx& ctx, const wronggpu_home::View& view, const CardSource& cards, const PageOptions& options)
{
    DrawStatusBar(ctx, view);
    ImGui::Spacing();

    if (wronggpu_home::CardsSideBySide(ImGui::GetContentRegionAvail().x, ctx.scale) &&
        ImGui::BeginTable("##WrongGpuCards", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX))
    {
        ImGui::TableNextColumn();
        DrawCard(ctx, wronggpu_home::kUpscaling, view.upscaling, cards, options);
        ImGui::TableNextColumn();
        DrawCard(ctx, wronggpu_home::kFrameGeneration, view.frameGeneration, cards, options);
        ImGui::EndTable();
    }
    else
    {
        DrawCard(ctx, wronggpu_home::kUpscaling, view.upscaling, cards, options);
        ImGui::Spacing();
        DrawCard(ctx, wronggpu_home::kFrameGeneration, view.frameGeneration, cards, options);
    }
}

void DrawStateDot(const Ctx& ctx, ImVec2 center, uint32_t severity)
{
    auto* dl = ImGui::GetWindowDrawList();
    const float r = 4.0f * ctx.scale;
    const ImU32 col = Col(SeverityColor(severity), ctx.map);
    if (severity == wronggpu_home::kIdle || severity == wronggpu_home::kAuto)
        dl->AddCircle(center, r, col, 0, 1.5f * ctx.scale);
    else
        dl->AddCircleFilled(center, r, col);
}

float SaveStateWidth(const Ctx& ctx, const wronggpu_home::View& view)
{
    return 20.0f * ctx.scale + ImGui::CalcTextSize(SaveText(view).c_str()).x;
}

void DrawSaveState(const Ctx& ctx, const wronggpu_home::View& view)
{
    const float sc = ctx.scale;
    ImGui::AlignTextToFramePadding();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float line = ImGui::GetTextLineHeight();
    const float top = p0.y + ImGui::GetStyle().FramePadding.y;
    ImGui::Dummy(ImVec2(14.0f * sc, line));

    auto* dl = ImGui::GetWindowDrawList();
    if (view.saved)
    {
        // A check mark (the menu font has no glyph for it)
        const ImVec2 pts[3] = { ImVec2(p0.x + 2.0f * sc, top + line * 0.55f), ImVec2(p0.x + 5.5f * sc, top + line * 0.8f),
                                ImVec2(p0.x + 12.0f * sc, top + line * 0.25f) };
        dl->AddPolyline(pts, 3, Col(palette::Ok, ctx.map), 0, 1.8f * sc);
    }
    else
    {
        dl->AddCircleFilled(ImVec2(p0.x + 7.0f * sc, top + line * 0.5f), 4.0f * sc, Col(palette::Warn, ctx.map));
    }

    ImGui::SameLine(0.0f, 6.0f * sc);
    ImGui::TextColored(Mapped(view.saved ? palette::Fog : palette::Warn, ctx.map), "%s", SaveText(view).c_str());
}

void SidebarRow(const ImVec4& color, const std::string& full, const std::string& pageValue, const char* tooltip)
{
    const float avail = ImGui::GetContentRegionAvail().x;
    const std::vector<std::string> forms = wronggpu_home::SidebarForms(full, pageValue);
    if (forms.empty())
        return;

    std::string shown;
    for (const auto& form : forms)
    {
        if (ImGui::CalcTextSize(form.c_str()).x <= avail)
        {
            shown = form;
            break;
        }
    }

    // None fits: the shortest form, cut where "..." still fits
    if (shown.empty())
    {
        shown = forms.back();
        while (!shown.empty() && ImGui::CalcTextSize((shown + "...").c_str()).x > avail)
            shown.pop_back();
        while (!shown.empty() && shown.back() == ' ')
            shown.pop_back();
        shown += "...";
    }

    ImGui::TextColored(color, "%s", shown.c_str());

    const bool shortened = shown != forms.front();
    const bool hasTip = tooltip != nullptr && tooltip[0] != '\0';
    if ((shortened || hasTip) && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        if (shortened)
            ImGui::TextUnformatted(full.c_str());
        if (shortened && hasTip)
            ImGui::Separator();
        if (hasTip)
            ImGui::TextUnformatted(tooltip);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

} // namespace wronggpu_page
