// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <cmath>
#include <imgui.h>
namespace cw {
void AppShell::tempoPanel() {
    if (ImGui::Button(L("Tempo map"))) {
        tempoEdit_ = TempoMap(document_).bpmAt(seekBeat_);
        ImGui::OpenPopup("##tempo-map");
    }
    auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    tempoButtonBox_ = {a.x, a.y, b.x, b.y};
    if (!ImGui::BeginPopup("##tempo-map"))
        return;
    ImGui::TextDisabled("%s", L("Tempo changes keep notes at their beat positions."));
    ImGui::Text("%s: %.3f / %.2f BPM", L("Playhead"), seekBeat_,
                TempoMap(document_).bpmAt(seekBeat_));
    ImGui::SetNextItemWidth(110);
    ImGui::InputDouble("BPM##new-tempo", &tempoEdit_, 0, 0, "%.2f");
    if (!std::isfinite(tempoEdit_))
        tempoEdit_ = document_.bpm;
    tempoEdit_ = std::clamp(tempoEdit_, 10., 1000.);
    ImGui::SameLine();
    if (ImGui::Button(L("Apply tempo at cursor"))) {
        auto before = document_;
        stop();
        auto point = std::find_if(document_.tempo.begin(), document_.tempo.end(), [&](auto &v) {
            return std::abs(v.at.value() - seekBeat_) < 1e-6;
        });
        if (point != document_.tempo.end())
            point->bpm = tempoEdit_;
        else if (document_.tempo.size() < 128)
            document_.tempo.push_back({newId(), Beat::fromDouble(seekBeat_), tempoEdit_});
        std::sort(document_.tempo.begin(), document_.tempo.end(),
                  [](auto &x, auto &y) { return x.at.value() < y.at.value(); });
        changed(before);
    }
    a = ImGui::GetItemRectMin();
    b = ImGui::GetItemRectMax();
    tempoAddBox_ = {a.x, a.y, b.x, b.y};
    ImGui::BeginChild("##tempo-list", ImVec2(650, 220));
    for (std::size_t i = 0; i < document_.tempo.size(); ++i) {
        auto &point = document_.tempo[i];
        ImGui::PushID(point.id.c_str());
        double beat = point.at.value(), bpm = point.bpm;
        ImGui::SetNextItemWidth(100);
        if (ImGui::InputDouble(L("Beat"), &beat, 0, 0, "%.3f") && std::isfinite(beat)) {
            double low = i ? document_.tempo[i - 1].at.value() + .00001 : 0;
            double high = i + 1 < document_.tempo.size()
                              ? document_.tempo[i + 1].at.value() - .00001
                              : 1000000;
            if (high >= low)
                point.at = Beat::fromDouble(std::clamp(beat, low, high));
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100);
        if (ImGui::InputDouble("BPM", &bpm, 0, 0, "%.2f") && std::isfinite(bpm))
            point.bpm = std::clamp(bpm, 10., 1000.);
        ImGui::SameLine();
        ImGui::BeginDisabled(i+1==document_.tempo.size());
        ImGui::Checkbox(L("Linear to next"), &point.linearToNext);
        a=ImGui::GetItemRectMin();b=ImGui::GetItemRectMax();
        if(i==0)tempoRampBox_={a.x,a.y,b.x,b.y};
        if(i+1==document_.tempo.size())tempoLastRampBox_={a.x,a.y,b.x,b.y};
        ImGui::EndDisabled();
        ImGui::SameLine();
        bool remove = ImGui::SmallButton(L("Delete"));
        ImGui::PopID();
        if (remove) {
            auto before = document_;
            stop();
            document_.tempo.erase(document_.tempo.begin() + i);
            changed(before);
            break;
        }
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}
} // namespace cw
