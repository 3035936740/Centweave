// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/NoteQuantize.h"
#include "core/NoteTranspose.h"
#include "core/NoteVelocity.h"
#include "core/NoteDuplicate.h"
#include "core/NoteTimeTransform.h"
#include "ui/AppShell.h"
#include <imgui.h>
namespace cw {
void AppShell::duplicateSelectedNotes() {
    auto selection=effectiveNoteSelection();
    try {
        auto next=document_;
        auto ids=duplicateNotes(next.patterns[patternIndex_],selection,document_.channels[channelIndex_].id);
        if(ids.empty()) return;
        validate(next);
        auto before=document_;document_.patterns[patternIndex_]=std::move(next.patterns[patternIndex_]);
        changed(before);
        noteSelection_.clear();noteSelection_.insert(ids.begin(),ids.end());selected_=ids.front();
    } catch(const std::exception &e) {status_=e.what();}
}
void AppShell::noteTimeTransformPanel() {
    auto box=[](auto &target){auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();target={a.x,a.y,b.x,b.y};};
    auto selection=effectiveNoteSelection();
    if(ImGui::Button(L("Transform selected time"))) {
        try {
            noteTimeOrigin_=selectedNoteTimeOrigin(document_.patterns[patternIndex_],selection,document_.channels[channelIndex_].id).value_or(Beat{});
            noteTimeStart_=noteTimeOrigin_.value();noteTimeNumerator_=noteTimeDenominator_=1;noteTimeScaleGlide_=true;
            ImGui::OpenPopup("##note-time-transform");
        } catch(const std::exception &e) {status_=e.what();}
    }
    box(noteTimeBox_);if(!ImGui::BeginPopup("##note-time-transform")) return;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+450);
    ImGui::TextWrapped("%s",L("Moves the first selected note and scales note spacing and duration. Current track only; pitch, velocity and IDs stay unchanged."));
    ImGui::PopTextWrapPos();
    ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Selection start beat"),&noteTimeStart_,0,0,"%.6f");
    ImGui::SetNextItemWidth(120);ImGui::InputInt(L("Time scale numerator"),&noteTimeNumerator_);
    ImGui::SetNextItemWidth(120);ImGui::InputInt(L("Time scale denominator"),&noteTimeDenominator_);
    ImGui::TextDisabled("%s",L("Time ratio: 2/1 doubles duration; 1/2 halves it. Both integers must be 1-1024."));
    ImGui::Checkbox(L("Scale active glide time"),&noteTimeScaleGlide_);
    std::optional<Document> next;std::size_t changes=0;
    try {
        if(noteTimeNumerator_<1 || noteTimeNumerator_>1024 || noteTimeDenominator_<1 || noteTimeDenominator_>1024)
            throw std::invalid_argument("Invalid musical time scale");
        const auto start=noteTimeStart_==noteTimeOrigin_.value() ? noteTimeOrigin_ : Beat::fromDouble(noteTimeStart_);
        next=document_;changes=transformNoteTimes(next->patterns[patternIndex_],selection,document_.channels[channelIndex_].id,start,Beat(noteTimeNumerator_,noteTimeDenominator_),noteTimeScaleGlide_);
        validate(*next);ImGui::Text("%s: %zu",L("Notes changed"),changes);
        int rows=0;
        for(std::size_t i=0;i<next->patterns[patternIndex_].notes.size() && rows<5;++i) {
            const auto &a=document_.patterns[patternIndex_].notes[i],&b=next->patterns[patternIndex_].notes[i];
            if(a==b) continue;
            ImGui::Text("%s %.6f -> %.6f | %s %.6f -> %.6f",L("Start / beats"),a.start.value(),b.start.value(),L("Length / beats"),a.duration.value(),b.duration.value());++rows;
        }
    } catch(const std::exception &e) {next.reset();ImGui::TextWrapped("%s",L(e.what()));}
    ImGui::BeginDisabled(!next || !changes);
    if(ImGui::Button(L("Apply note time"))) {auto before=document_;document_=std::move(*next);changed(before);ImGui::CloseCurrentPopup();}
    box(noteTimeApplyBox_);ImGui::EndDisabled();ImGui::SameLine();
    if(ImGui::Button(L("Cancel"))) ImGui::CloseCurrentPopup();box(noteTimeCancelBox_);
    ImGui::EndPopup();
}
void AppShell::quantizePanel() {
    auto box = [](auto &target) {
        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        target = {a.x, a.y, b.x, b.y};
    };
    if (ImGui::Button(L("Quantize selected"))) {
        quantizeDivision_ = snapDivision_;
        ImGui::OpenPopup("##quantize");
    }
    box(quantizeButtonBox_);
    quantizePopupOpen_ = ImGui::BeginPopup("##quantize");
    if (!quantizePopupOpen_)
        return;
    ImGui::TextUnformatted(L("Quantize selected"));
    ImGui::TextWrapped("%s",
                       L("Current track selection only; pitch, velocity and glide are preserved"));
    ImGui::SetNextItemWidth(130);
    ImGui::InputInt(L("Grid denominator"), &quantizeDivision_);
    quantizeDivision_ = std::clamp(quantizeDivision_, 1, 1024);
    ImGui::Text("%s: 1/%d", L("Time grid"), quantizeDivision_);
    ImGui::Checkbox(L("Quantize starts"), &quantizeStarts_);
    ImGui::SameLine();
    ImGui::Checkbox(L("Quantize lengths"), &quantizeLengths_);
    ImGui::SetNextItemWidth(240);
    ImGui::SliderFloat(L("Strength / percent"), &quantizeStrength_, 0, 100, "%.0f");
    ImGui::SetNextItemWidth(240);
    ImGui::SliderFloat(L("Swing / percent"), &quantizeSwing_, 0, 49, "%.0f");
    auto selected = effectiveNoteSelection();
    auto preview = document_.patterns[patternIndex_];
    try {
        const QuantizeSettings settings{quantizeDivision_, quantizeStrength_ / 100.,
                                        quantizeSwing_ / 100., quantizeStarts_, quantizeLengths_};
        auto changes =
            quantizeNotes(preview, selected, document_.channels[channelIndex_].id, settings);
        ImGui::Text("%s: %zu", L("Notes changed"), changes);
        int rows = 0;
        for (std::size_t i = 0; i < preview.notes.size() && rows < 5; ++i)
            if (!(preview.notes[i] == document_.patterns[patternIndex_].notes[i])) {
                const auto &a = document_.patterns[patternIndex_].notes[i], &b = preview.notes[i];
                ImGui::Text("%s %.4f -> %.4f | %s %.4f -> %.4f", L("Start / beats"),
                            a.start.value(), b.start.value(), L("Length / beats"),
                            a.duration.value(), b.duration.value());
                ++rows;
            }
        ImGui::BeginDisabled(!changes);
        if (ImGui::Button(L("Apply quantize"))) {
            auto before = document_, next = document_;
            next.patterns[patternIndex_] = std::move(preview);
            validate(next);
            document_ = std::move(next);
            changed(before);
            status_ = "Selected notes quantized; Undo restores timing";
            ImGui::CloseCurrentPopup();
        }
        box(quantizeApplyBox_);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(L("Cancel")))
            ImGui::CloseCurrentPopup();
        box(quantizeCancelBox_);
    } catch (const std::exception &e) {
        ImGui::TextWrapped("%s", L(e.what()));
    }
    ImGui::EndPopup();
}
void AppShell::transposePanel() {
    auto box=[](auto &target){auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();target={a.x,a.y,b.x,b.y};};
    if(ImGui::Button(L("Transpose selected"))) {
        transposeSemitones_=0;transposeCents_=0;ImGui::OpenPopup("##transpose-notes");
    }
    box(transposeButtonBox_);
    if(ImGui::IsItemHovered()) ImGui::SetTooltip("%s",L("Roll shortcuts: Up/Down semitone, Shift octave, Ctrl 1 cent. Nonzero transposition clears ratio annotations."));
    if(!ImGui::BeginPopup("##transpose-notes")) return;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+460);
    ImGui::TextWrapped("%s",L("Current track selection only. Transposition preserves timing, velocity, glide and pitch binding; no scale snapping."));
    ImGui::TextWrapped("%s",L("Nonzero transposition clears the old exact-ratio annotation."));
    ImGui::PopTextWrapPos();
    ImGui::SetNextItemWidth(130);ImGui::InputInt(L("Semitones"),&transposeSemitones_);
    ImGui::SetNextItemWidth(130);ImGui::InputDouble(L("Fine offset cents"),&transposeCents_,0,0,"%.4f");
    auto selected=effectiveNoteSelection();
    try {
        if(transposeSemitones_<-120 || transposeSemitones_>120 || !std::isfinite(transposeCents_) || std::abs(transposeCents_)>100)
            throw std::invalid_argument("Invalid transpose offset");
        const double cents=transposeSemitones_*100.+transposeCents_;
        auto next=document_;
        auto changes=transposeNotes(next.patterns[patternIndex_],selected,document_.channels[channelIndex_].id,cents,document_.referenceHz);
        validate(next);ImGui::Text("%s: %zu | %+.4f cent",L("Notes changed"),changes,cents);
        int rows=0;
        for(std::size_t i=0;i<next.patterns[patternIndex_].notes.size() && rows<5;++i) {
            const auto &a=document_.patterns[patternIndex_].notes[i],&b=next.patterns[patternIndex_].notes[i];
            if(a.pitch==b.pitch) continue;
            auto from=describePitch(a.pitch.hz(document_.referenceHz),document_.referenceHz,flatNames_);
            auto to=describePitch(b.pitch.hz(document_.referenceHz),document_.referenceHz,flatNames_);
            ImGui::Text("%s -> %s | %s -> %s",from.name.c_str(),to.name.c_str(),from.frequency.c_str(),to.frequency.c_str());++rows;
        }
        ImGui::BeginDisabled(!changes);
        if(ImGui::Button(L("Apply transpose"))) {auto before=document_;document_=std::move(next);changed(before);ImGui::CloseCurrentPopup();}
        box(transposeApplyBox_);ImGui::EndDisabled();
    } catch(const std::exception &e) {
        ImGui::TextWrapped("%s",L(e.what()));ImGui::BeginDisabled();ImGui::Button(L("Apply transpose"));box(transposeApplyBox_);ImGui::EndDisabled();
    }
    ImGui::SameLine();if(ImGui::Button(L("Cancel"))) ImGui::CloseCurrentPopup();box(transposeCancelBox_);
    ImGui::EndPopup();
}
void AppShell::velocityAdjustPanel() {
    auto box=[](auto &target){auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();target={a.x,a.y,b.x,b.y};};
    if(ImGui::Button(L("Adjust selected velocity"))) {
        velocityAdjustMode_=0;velocityAdjustPercent_=75;ImGui::OpenPopup("##velocity-adjust");
    }
    box(velocityAdjustBox_);if(!ImGui::BeginPopup("##velocity-adjust")) return;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+440);
    ImGui::TextWrapped("%s",L("Current track selection only; pitch, timing and glide stay unchanged. Scaled velocity is capped at 100%."));
    ImGui::PopTextWrapPos();
    const char *modes[]{L("Set velocity"),L("Scale velocity")};
    ImGui::SetNextItemWidth(180);
    if(ImGui::Combo(L("Adjustment mode"),&velocityAdjustMode_,modes,2)) velocityAdjustPercent_=velocityAdjustMode_==0 ? 75 : 100;
    ImGui::SetNextItemWidth(130);ImGui::InputDouble(L("Amount percent"),&velocityAdjustPercent_,0,0,"%.2f");
    auto selected=effectiveNoteSelection();
    try {
        auto next=document_;
        auto changes=adjustNoteVelocities(next.patterns[patternIndex_],selected,document_.channels[channelIndex_].id,velocityAdjustMode_==1,velocityAdjustPercent_);
        validate(next);ImGui::Text("%s: %zu",L("Notes changed"),changes);
        int rows=0;
        for(std::size_t i=0;i<next.patterns[patternIndex_].notes.size() && rows<5;++i) {
            const auto &a=document_.patterns[patternIndex_].notes[i],&b=next.patterns[patternIndex_].notes[i];
            if(a.velocity==b.velocity) continue;
            auto pitch=describePitch(a.pitch.hz(document_.referenceHz),document_.referenceHz,flatNames_);
            ImGui::Text("%s | %.2f%% -> %.2f%%",pitch.name.c_str(),a.velocity*100,b.velocity*100);++rows;
        }
        ImGui::BeginDisabled(!changes);
        if(ImGui::Button(L("Apply velocity"))) {auto before=document_;document_=std::move(next);changed(before);ImGui::CloseCurrentPopup();}
        box(velocityAdjustApplyBox_);ImGui::EndDisabled();
    } catch(const std::exception &e) {
        ImGui::TextWrapped("%s",L(e.what()));ImGui::BeginDisabled();ImGui::Button(L("Apply velocity"));box(velocityAdjustApplyBox_);ImGui::EndDisabled();
    }
    ImGui::SameLine();if(ImGui::Button(L("Cancel"))) ImGui::CloseCurrentPopup();box(velocityAdjustCancelBox_);
    ImGui::EndPopup();
}
} // namespace cw
