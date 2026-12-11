#include "ReplayUi.hpp"
#include "BedrockTheme.hpp"
#include "CinematicCamera.hpp"
#include "ReplayVoice.hpp"

#include <imgui.h>
#include <algorithm>
#include <cstdio>

namespace bedrocktools::replay {
namespace {

std::string exportClock(std::uint32_t tick) {
    char text[32]{};
    std::snprintf(text, sizeof(text), "%02u:%02u.%02u", tick / 1200, tick / 20 % 60, tick % 20 * 5);
    return text;
}

void selectedColors() {
    ImGui::PushStyleColor(ImGuiCol_Button, theme::Green);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::GreenHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::GreenActive);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::GreenLight);
}

} // namespace

void ReplayUi::drawExportPopup() {
    if (mOpenExportPopup) {
        ImGui::OpenPopup("Экспорт повтора в MP4");
        mOpenExportPopup = false;
    }
    const auto display = ImGui::GetIO().DisplaySize;
    const float s = std::clamp(display.y / 720.f, .78f, 1.45f);
    const float width = std::max(1.f, std::min(840.f * s, display.x - 32.f * s));
    const float height = std::max(1.f, std::min(440.f * s, display.y - 32.f * s));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(.5f, .5f));
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::PanelDark);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::BorderOuter);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextPrimary);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, theme::TextMuted);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::PanelStone);
    ImGui::PushStyleColor(ImGuiCol_Button, theme::StoneBtn);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::StoneBtnHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::StoneBtnActive);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::PanelInset);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, theme::GreenLight);
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, theme::Green);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.f * s, 16.f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.f * s, 8.f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.f * s, 8.f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.f);
    const bool visible = ImGui::BeginPopupModal("Экспорт повтора в MP4", nullptr,
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
        | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
    mModalVisible.store(visible, std::memory_order_release);
    if (visible) {
        auto* draw = ImGui::GetWindowDrawList();
        const auto pos = ImGui::GetWindowPos();
        const auto winSize = ImGui::GetWindowSize();
        theme::drawBevelPanel(draw, pos, ImVec2(pos.x + winSize.x, pos.y + winSize.y),
            theme::PanelDark, theme::BevelLight, theme::BevelDark, theme::BorderOuter, s);
        // Top Minecraft emerald/green header strip
        draw->AddRectFilled(ImVec2(pos.x + 2.f * s, pos.y + 2.f * s),
            ImVec2(pos.x + winSize.x - 2.f * s, pos.y + 6.f * s), theme::Green, 0.f);

        const auto header = ImGui::GetCursorScreenPos();
        const float iconSize = 42.f * s;
        theme::drawBevelPanel(draw, header, ImVec2(header.x + iconSize, header.y + iconSize),
            theme::PanelStone, theme::BevelLight, theme::BevelDark, theme::BorderOuter, s);
        if (const auto logo = logoTexture()) {
            draw->AddImage(reinterpret_cast<ImTextureID>(static_cast<std::uintptr_t>(logo)),
                ImVec2(header.x + 6.f * s, header.y + 6.f * s),
                ImVec2(header.x + iconSize - 6.f * s, header.y + iconSize - 6.f * s));
        }
        const float titleX = header.x + iconSize + 13.f * s;
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 1.18f,
            ImVec2(titleX, header.y + 2.f * s), theme::TextPrimary, "ЭКСПОРТ В MP4");
        draw->AddText(ImVec2(titleX, header.y + 24.f * s), theme::TextMuted, "Сохранение повтора в видеофайл");
        ImGui::Dummy(ImVec2(1, 46.f * s));

        const auto times = CinematicCamera::get().timeKeyframes();
        const bool validRange = times.size() >= 2 && times.front() < times.back();
        ImGui::PushStyleColor(ImGuiCol_Text, validRange ? theme::GoldTime : IM_COL32(236, 118, 118, 255));
        if (validRange) {
            ImGui::Text("ДИАПАЗОН ВРЕМЕНИ:  %s  —  %s",
                exportClock(times.front()).c_str(), exportClock(times.back()).c_str());
        } else {
            ImGui::TextWrapped("Добавьте минимум 2 разные метки времени на таймлайне, чтобы задать диапазон экспорта.");
        }
        ImGui::PopStyleColor();
        ImGui::Spacing();

        const float footerHeight = 48.f * s;
        const float bodyHeight = std::max(1.f, ImGui::GetContentRegionAvail().y - footerHeight);
        ImGui::BeginChild("##ExportSettingsBody", ImVec2(0, bodyHeight), false);
        const float contentWidth = ImGui::GetContentRegionAvail().x;
        const bool columns = contentWidth >= 510.f * s;
        const float gap = 12.f * s;
        const float leftWidth = columns ? (contentWidth - gap) * .50f : contentWidth;
        const float cardHeight = 232.f * s;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.f * s, 10.f * s));
        ImGui::BeginChild("##ExportResolution", ImVec2(leftWidth, cardHeight), true, ImGuiWindowFlags_NoScrollbar);
        ImGui::TextDisabled("РАЗРЕШЕНИЕ");
        struct Preset { const char* label; int width, height; };
        const Preset presets[] = {
            {"1080p   (16:9 Горизонтально)", 1920, 1080},
            {"1080p   (9:16 Вертикально)", 1080, 1920},
            {"720p    (16:9 Стандарт)", 1280, 720}
        };
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.5f);
        for (const auto& preset : presets) {
            const bool selected = mExportSettings.width == preset.width && mExportSettings.height == preset.height;
            if (selected) selectedColors();
            if (ImGui::Button(preset.label, ImVec2(-1, 42.f * s))) {
                mExportSettings.width = preset.width;
                mExportSettings.height = preset.height;
            }
            if (selected) ImGui::PopStyleColor(4);
        }
        ImGui::PopStyleVar();
        ImGui::Spacing();
        const bool hasVoice = ReplayVoice::get().hasVoiceData();
        if (!hasVoice) ImGui::BeginDisabled();
        ImGui::Checkbox("3D-голос VoiceCraft (AAC)", &mExportSettings.includeVoice);
        if (!hasVoice) {
            ImGui::EndDisabled();
            ImGui::TextDisabled("Нет голосовой дорожки в повторе");
        } else {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::EmeraldVoice),
                "Голосовые дорожки будут смикшированы в 3D");
        }
        ImGui::EndChild();

        if (columns) ImGui::SameLine(0, gap);
        ImGui::BeginChild("##ExportQuality", ImVec2(columns ? contentWidth - leftWidth - gap : contentWidth, cardHeight),
            true, ImGuiWindowFlags_NoScrollbar);
        ImGui::TextDisabled("ЧАСТОТА КАДРОВ (FPS)");
        const float fpsWidth = (ImGui::GetContentRegionAvail().x - 2.f * ImGui::GetStyle().ItemSpacing.x) / 3.f;
        const int rates[] = {24, 30, 60};
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.5f);
        for (int i = 0; i < 3; ++i) {
            if (i) ImGui::SameLine();
            char label[24]{};
            std::snprintf(label, sizeof(label), "%d FPS", rates[i]);
            const bool selected = mExportSettings.frameRate == rates[i];
            if (selected) selectedColors();
            if (ImGui::Button(label, ImVec2(fpsWidth, 38.f * s))) mExportSettings.frameRate = rates[i];
            if (selected) ImGui::PopStyleColor(4);
        }
        ImGui::PopStyleVar();
        ImGui::Spacing();
        int bitrate = std::clamp(mExportSettings.bitrate / 1000000, 1, 50);
        ImGui::TextDisabled("БИТРЕЙТ ВИДЕО");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderInt("##ExportBitrate", &bitrate, 1, 50, "%d Мбит/с")) {
            mExportSettings.bitrate = bitrate * 1000000;
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextDisabled("ИТОГ: %d x %d  |  %d FPS", mExportSettings.width, mExportSettings.height, mExportSettings.frameRate);
        ImGui::TextDisabled("АУДИО: %s", (hasVoice && mExportSettings.includeVoice) ? "AAC 48 кГц Стерео 3D" : "Без звука");
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::EndChild();

        const float actionWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * .5f;
        theme::pushStoneButtonColors();
        if (ImGui::Button("Отмена", ImVec2(actionWidth, 40.f * s))) ImGui::CloseCurrentPopup();
        ImGui::PopStyleColor(4);
        ImGui::SameLine();
        if (!validRange) ImGui::BeginDisabled();
        theme::pushGreenButtonColors();
        if (ImGui::Button("Начать экспорт", ImVec2(actionWidth, 40.f * s))) {
            if (ReplayExporter::get().beginCurrent(mExportSettings)) ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(4);
        if (!validRange) ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(6);
    ImGui::PopStyleColor(11);
}

} // namespace bedrocktools::replay
