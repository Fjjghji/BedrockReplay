#pragma once

#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace bedrocktools::replay::theme {

// Authentic Minecraft Bedrock Ore UI + Classic Stone palette
inline constexpr ImU32 BgBackdrop     = IM_COL32(18, 19, 21, 248);
inline constexpr ImU32 PanelDark      = IM_COL32(33, 34, 36, 252);
inline constexpr ImU32 PanelStone     = IM_COL32(49, 50, 51, 255);
inline constexpr ImU32 PanelInset     = IM_COL32(22, 23, 25, 255);
inline constexpr ImU32 BorderOuter    = IM_COL32(12, 12, 13, 255);
inline constexpr ImU32 BorderSubtle   = IM_COL32(72, 74, 78, 255);
inline constexpr ImU32 BevelLight     = IM_COL32(106, 108, 112, 255);
inline constexpr ImU32 BevelDark      = IM_COL32(24, 25, 27, 255);

inline constexpr ImU32 TextPrimary    = IM_COL32(244, 244, 244, 255);
inline constexpr ImU32 TextMuted      = IM_COL32(178, 180, 184, 255);
inline constexpr ImU32 TextDisabled   = IM_COL32(122, 125, 130, 255);

// Minecraft Green (Primary / Play / Confirm)
inline constexpr ImU32 Green          = IM_COL32(60, 133, 39, 255);
inline constexpr ImU32 GreenHover     = IM_COL32(77, 162, 51, 255);
inline constexpr ImU32 GreenActive    = IM_COL32(45, 102, 29, 255);
inline constexpr ImU32 GreenLight     = IM_COL32(114, 198, 76, 255);
inline constexpr ImU32 GreenShadow    = IM_COL32(31, 74, 20, 255);

// Bedrock Stone Button
inline constexpr ImU32 StoneBtn       = IM_COL32(72, 74, 77, 255);
inline constexpr ImU32 StoneBtnHover  = IM_COL32(94, 96, 100, 255);
inline constexpr ImU32 StoneBtnActive = IM_COL32(54, 56, 59, 255);

// Semantic Minecraft accents
inline constexpr ImU32 BlueDiamond    = IM_COL32(55, 134, 204, 255);
inline constexpr ImU32 BlueHover      = IM_COL32(76, 156, 224, 255);
inline constexpr ImU32 BlueActive     = IM_COL32(41, 104, 162, 255);
inline constexpr ImU32 GoldTime       = IM_COL32(232, 184, 56, 255);
inline constexpr ImU32 EmeraldVoice   = IM_COL32(46, 178, 125, 255);
inline constexpr ImU32 EmeraldHover   = IM_COL32(62, 202, 146, 255);
inline constexpr ImU32 EmeraldActive  = IM_COL32(34, 140, 96, 255);
inline constexpr ImU32 RedDanger      = IM_COL32(184, 52, 52, 255);
inline constexpr ImU32 RedHover       = IM_COL32(209, 68, 68, 255);
inline constexpr ImU32 RedActive      = IM_COL32(146, 38, 38, 255);

inline void pushGreenButtonColors() {
    ImGui::PushStyleColor(ImGuiCol_Button, Green);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GreenHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, GreenActive);
    ImGui::PushStyleColor(ImGuiCol_Text, TextPrimary);
}

inline void pushBlueButtonColors() {
    ImGui::PushStyleColor(ImGuiCol_Button, BlueDiamond);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, BlueHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, BlueActive);
    ImGui::PushStyleColor(ImGuiCol_Text, TextPrimary);
}

inline void pushVoiceButtonColors() {
    ImGui::PushStyleColor(ImGuiCol_Button, EmeraldVoice);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EmeraldHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, EmeraldActive);
    ImGui::PushStyleColor(ImGuiCol_Text, TextPrimary);
}

inline void pushDangerButtonColors() {
    ImGui::PushStyleColor(ImGuiCol_Button, RedDanger);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, RedHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, RedActive);
    ImGui::PushStyleColor(ImGuiCol_Text, TextPrimary);
}

inline void pushStoneButtonColors() {
    ImGui::PushStyleColor(ImGuiCol_Button, StoneBtn);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, StoneBtnHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, StoneBtnActive);
    ImGui::PushStyleColor(ImGuiCol_Text, TextPrimary);
}

// Draws an authentic crisp-edged Minecraft Bedrock 3D stone/Ore-UI beveled container
inline void drawBevelPanel(
    ImDrawList* draw,
    ImVec2 min,
    ImVec2 max,
    ImU32 fill = PanelStone,
    ImU32 lightEdge = BevelLight,
    ImU32 darkEdge = BevelDark,
    ImU32 outerOutline = BorderOuter,
    float scale = 1.0f
) {
    if (!draw) return;
    const float px = std::max(1.0f, std::round(1.5f * scale));
    const float ledge = std::max(2.0f, std::round(2.5f * scale));
    draw->AddRectFilled(min, max, fill, 0.0f);
    // Top and left highlight
    draw->AddRectFilled(ImVec2(min.x + px, min.y + px), ImVec2(max.x - px, min.y + px * 2.0f), lightEdge, 0.0f);
    draw->AddRectFilled(ImVec2(min.x + px, min.y + px), ImVec2(min.x + px * 2.0f, max.y - px), lightEdge, 0.0f);
    // Bottom and right depth ledge
    draw->AddRectFilled(ImVec2(min.x + px, max.y - px - ledge), ImVec2(max.x - px, max.y - px), darkEdge, 0.0f);
    draw->AddRectFilled(ImVec2(max.x - px - ledge * 0.7f, min.y + px), ImVec2(max.x - px, max.y - px), darkEdge, 0.0f);
    // Crisp dark outer Minecraft border
    draw->AddRect(min, max, outerOutline, 0.0f, 0, px);
}

// Draws a recessed Minecraft Bedrock slot / track well
inline void drawInsetSlot(ImDrawList* draw, ImVec2 min, ImVec2 max, float scale = 1.0f) {
    if (!draw) return;
    const float px = std::max(1.0f, std::round(1.5f * scale));
    draw->AddRectFilled(min, max, PanelInset, 0.0f);
    draw->AddRectFilled(min, ImVec2(max.x, min.y + px), BorderOuter, 0.0f);
    draw->AddRectFilled(min, ImVec2(min.x + px, max.y), BorderOuter, 0.0f);
    draw->AddRectFilled(ImVec2(min.x, max.y - px), max, BorderSubtle, 0.0f);
    draw->AddRectFilled(ImVec2(max.x - px, min.y), max, BorderSubtle, 0.0f);
}

// Authentic Minecraft green XP-style segmented progress bar
inline void drawXpProgressBar(ImDrawList* draw, ImVec2 min, ImVec2 max, float progress, float scale = 1.0f) {
    if (!draw) return;
    progress = std::clamp(progress, 0.0f, 1.0f);
    const float px = std::max(1.0f, std::round(1.5f * scale));
    draw->AddRectFilled(min, max, IM_COL32(18, 22, 18, 255), 0.0f);
    draw->AddRect(min, max, BorderOuter, 0.0f, 0, px);
    const float innerL = min.x + px;
    const float innerR = max.x - px;
    const float innerT = min.y + px;
    const float innerB = max.y - px;
    if (progress > 0.0f && innerR > innerL && innerB > innerT) {
        const float fillR = innerL + (innerR - innerL) * progress;
        draw->AddRectFilled(ImVec2(innerL, innerT), ImVec2(fillR, innerB), Green, 0.0f);
        draw->AddRectFilled(ImVec2(innerL, innerT), ImVec2(fillR, innerT + std::max(2.0f, (innerB - innerT) * 0.28f)), GreenLight, 0.0f);
        draw->AddRectFilled(ImVec2(innerL, innerB - std::max(2.0f, (innerB - innerT) * 0.24f)), ImVec2(fillR, innerB), GreenShadow, 0.0f);
    }
    // Classic subtle Minecraft bar notches
    constexpr int Segments = 10;
    for (int i = 1; i < Segments; ++i) {
        const float x = innerL + (innerR - innerL) * (static_cast<float>(i) / static_cast<float>(Segments));
        draw->AddLine(ImVec2(x, innerT), ImVec2(x, innerB), IM_COL32(12, 14, 12, 160), px);
    }
}

inline void applyBedrockImGuiStyle(float scale) {
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.FramePadding = ImVec2(12.0f, 8.0f);
    style.ItemSpacing = ImVec2(8.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 5.0f);
    // Sharp Minecraft pixel corners
    style.WindowRounding = 0.0f;
    style.ChildRounding = 0.0f;
    style.FrameRounding = 0.0f;
    style.PopupRounding = 0.0f;
    style.ScrollbarRounding = 0.0f;
    style.GrabRounding = 0.0f;
    style.TabRounding = 0.0f;
    style.ScrollbarSize = 15.0f;
    style.GrabMinSize = 18.0f;
    style.WindowBorderSize = 2.0f;
    style.ChildBorderSize = 1.5f;
    style.FrameBorderSize = 1.5f;
    style.PopupBorderSize = 2.0f;
    style.ScaleAllSizes(scale);

    auto* c = style.Colors;
    c[ImGuiCol_WindowBg]        = ImGui::ColorConvertU32ToFloat4(PanelDark);
    c[ImGuiCol_ChildBg]         = ImGui::ColorConvertU32ToFloat4(PanelInset);
    c[ImGuiCol_PopupBg]         = ImGui::ColorConvertU32ToFloat4(PanelDark);
    c[ImGuiCol_Border]          = ImGui::ColorConvertU32ToFloat4(BorderSubtle);
    c[ImGuiCol_BorderShadow]    = ImGui::ColorConvertU32ToFloat4(BorderOuter);
    c[ImGuiCol_Text]            = ImGui::ColorConvertU32ToFloat4(TextPrimary);
    c[ImGuiCol_TextDisabled]    = ImGui::ColorConvertU32ToFloat4(TextMuted);
    c[ImGuiCol_Button]          = ImGui::ColorConvertU32ToFloat4(StoneBtn);
    c[ImGuiCol_ButtonHovered]   = ImGui::ColorConvertU32ToFloat4(StoneBtnHover);
    c[ImGuiCol_ButtonActive]    = ImGui::ColorConvertU32ToFloat4(StoneBtnActive);
    c[ImGuiCol_FrameBg]         = ImGui::ColorConvertU32ToFloat4(PanelInset);
    c[ImGuiCol_FrameBgHovered]  = ImGui::ColorConvertU32ToFloat4(PanelStone);
    c[ImGuiCol_FrameBgActive]   = ImGui::ColorConvertU32ToFloat4(StoneBtn);
    c[ImGuiCol_Header]          = ImGui::ColorConvertU32ToFloat4(PanelStone);
    c[ImGuiCol_HeaderHovered]   = ImGui::ColorConvertU32ToFloat4(StoneBtnHover);
    c[ImGuiCol_HeaderActive]    = ImGui::ColorConvertU32ToFloat4(Green);
    c[ImGuiCol_SliderGrab]      = ImGui::ColorConvertU32ToFloat4(GreenLight);
    c[ImGuiCol_SliderGrabActive]= ImGui::ColorConvertU32ToFloat4(Green);
    c[ImGuiCol_Separator]       = ImGui::ColorConvertU32ToFloat4(BorderSubtle);
    c[ImGuiCol_CheckMark]       = ImGui::ColorConvertU32ToFloat4(GreenLight);
    c[ImGuiCol_ScrollbarBg]     = ImGui::ColorConvertU32ToFloat4(PanelInset);
    c[ImGuiCol_ScrollbarGrab]   = ImGui::ColorConvertU32ToFloat4(StoneBtn);
    c[ImGuiCol_ScrollbarGrabHovered] = ImGui::ColorConvertU32ToFloat4(StoneBtnHover);
    c[ImGuiCol_ScrollbarGrabActive]  = ImGui::ColorConvertU32ToFloat4(Green);
    c[ImGuiCol_ModalWindowDimBg]= ImVec4(0.03f, 0.03f, 0.04f, 0.78f);
}

} // namespace bedrocktools::replay::theme
