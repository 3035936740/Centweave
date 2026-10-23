// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/windows/FileDialogs.h"
#include "ui/AppShell.h"
#include "ui/PunchRangeView.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <imgui.h>
#include <limits>
namespace cw {
void AppShell::importAudioClip(const std::filesystem::path &path, double at, int row,double sourceOffsetSeconds) {
    if (document_.channels.size() >= 32)
        throw std::runtime_error("32 instrument channel limit");
    auto sample = SampleAsset::inspect(path);
    if (!sample.frames)
        throw std::runtime_error("Empty audio file");
    if(!std::isfinite(sourceOffsetSeconds) || sourceOffsetSeconds<0 || sourceOffsetSeconds*sample.sampleRate>double(sample.frames)-2)throw std::runtime_error("Recording compensation leaves fewer than two audio frames; WAV retained");
    const auto skipFrames=std::uint64_t(std::llround(sourceOffsetSeconds*sample.sampleRate));
    auto before = document_;
    stop();
    Channel channel;
    channel.id = newId();
    channel.name = pathToUtf8(path.stem());
    channel.kind = "sampler";
    channel.asset = pathToUtf8(path);
    channel.sampler.attack = channel.sampler.decay = channel.sampler.release = 0;
    channel.sampler.sustain = 1;
    if(skipFrames)channel.sampler.startSeconds=std::nextafter(double(skipFrames)/sample.sampleRate,std::numeric_limits<double>::infinity());
    channel.mixer = std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
    TempoMap tempo(document_);
    double duration =
        tempo.beatAt(tempo.secondsAt(at) + double(sample.frames-skipFrames) / sample.sampleRate) - at;
    Pattern pattern;
    pattern.id = newId();
    pattern.name = channel.name;
    pattern.notes.push_back({newId(), Beat{}, Beat::fromDouble(duration), Pitch{}, 1, channel.id});
    Clip clip;
    clip.id = newId();
    clip.patternId = pattern.id;
    clip.start = Beat::fromDouble(at);
    clip.length = Beat::fromDouble(duration);
    clip.row = int(document_.channels.size());
    clip.channelId = channel.id;
    (void)row;
    document_.channels.push_back(channel);
    document_.patterns.push_back(pattern);
    document_.clips.push_back(clip);
    channelIndex_ = document_.channels.size() - 1;
    patternIndex_ = document_.patterns.size() - 1;
    changed(before);
}
void AppShell::playlist() {
    ImGui::Begin("##playlist", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted(L("Playlist"));
    ImGui::SameLine();
    ImGui::TextDisabled("%s", L("Select a track, draw a note part, double-click to write notes."));
    ImGui::SameLine();
    ImGui::Checkbox(L("Time snap"), &document_.timeSnap);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130);
    ImGui::SliderFloat(L("Zoom"), &beatWidth_, 20, 180, "%.0f");
    ImGui::Checkbox(L("Automation"), &automationVisible_);
    ImGui::SameLine();
    if (ImGui::Button(L("Import audio clip"))) {
        try {
            auto file = chooseAudioFile();
            if (!file.empty())
                importAudioClip(file, seekBeat_, 0);
        } catch (const std::exception &e) {
            status_ = e.what();
        }
    }
    ImGui::SameLine();
    tempoPanel();
    ImGui::SameLine();
    if (document_.loopRange) {
        ImGui::Text("%s %.2f - %.2f", L("Loop range"), document_.loopStart.value(),
                    document_.loopEnd.value());
        ImGui::SameLine();
        if (ImGui::SmallButton(L("Use arrangement")))
            document_.loopRange = false;
    }
    ImGui::TextDisabled("%s", L("Draw clips; drag moves; right edge trims; Ctrl copies; double "
                                "click edits; ruler seeks."));
    if (!clipSelection_.empty()) {
        auto selected = std::find_if(document_.clips.begin(), document_.clips.end(),
                                     [&](auto &c) { return c.id == clipSelection_; });
        bool propertiesOpen =
            selected != document_.clips.end() && ImGui::TreeNode(L("Part properties"));
        if (selected != document_.clips.end()) {
            auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            partHeaderBox_ = {a.x, a.y, b.x, b.y};
        }
        if (propertiesOpen) {
            ImGui::Checkbox(L("Repeat part"), &selected->repeat);
            auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            partRepeatBox_ = {a.x, a.y, b.x, b.y};
            double source = selected->sourceOffset.value(), period = selected->loopLength.value(),
                   length = selected->length.value();
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80);
            if (ImGui::InputDouble(L("Source beat"), &source, 0, 0, "%.3f") &&
                std::isfinite(source))
                selected->sourceOffset = Beat::fromDouble(std::clamp(source, 0., 1000000.));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80);
            if (ImGui::InputDouble(L("Loop beats"), &period, 0, 0, "%.3f") && std::isfinite(period))
                selected->loopLength =
                    Beat::fromDouble(std::clamp(period, std::max(.25, length / 4096), 1000000.));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80);
            if (ImGui::InputDouble(L("Part beats"), &length, 0, 0, "%.3f") && std::isfinite(length))
                selected->length = Beat::fromDouble(
                    std::clamp(length, .25,
                               selected->repeat ? selected->loopLength.value() * 4096 : 1000000.));
            if (selected->repeat && selected->length.value() > selected->loopLength.value() * 4096)
                selected->repeat = false;
            ImGui::TextDisabled(
                "%s", L("The source window repeats; trimming never deletes original notes."));
            ImGui::TreePop();
        }
    }
    ImGui::Separator();
    auto origin = ImGui::GetCursorScreenPos();
    auto available = ImGui::GetContentRegionAvail();
    float header = 126, rowHeight = 58, ruler = 27, w = std::max(100.f, available.x - header),
          h = std::max(90.f, available.y - 23 - (automationVisible_ ? 195 : 0));
    auto draw = ImGui::GetWindowDrawList();
    auto mouse = ImGui::GetIO().MousePos;
    ImGui::InvisibleButton("##arrangement", ImVec2(available.x, h),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    bool hovered = ImGui::IsItemHovered();
    auto grid = ImVec2(origin.x + header, origin.y + ruler);
    rollDropBox_ = {grid.x, grid.y, grid.x + w, origin.y + h};
    auto x = [&](double beat) { return grid.x + float(beat - firstBeat_) * beatWidth_; };
    auto beatAt = [&](float px) {
        double beat = std::max(0., double(firstBeat_ + (px - grid.x) / beatWidth_));
        return document_.timeSnap && !ImGui::GetIO().KeyAlt ? std::round(beat * 4) / 4 : beat;
    };
    draw->AddRectFilled(origin, ImVec2(origin.x + available.x, origin.y + h),
                        light_ ? IM_COL32(245, 248, 251, 255) : IM_COL32(18, 42, 53, 255));
    draw->PushClipRect(origin, ImVec2(origin.x + available.x, origin.y + h), true);
    int rows = std::max(8, int(document_.channels.size()));
    auto clipRow = [&](const Clip &clip) {
        auto track = std::find_if(document_.channels.begin(), document_.channels.end(),
                                  [&](auto &c) { return c.id == clip.channelId; });
        return track == document_.channels.end() ? clip.row
                                                 : int(track - document_.channels.begin());
    };
    trackOffset_ = std::clamp(trackOffset_, 0, std::max(0, int(document_.channels.size()) - 1));
    for (int row = trackOffset_; row < rows; ++row) {
        float yy = grid.y + (row - trackOffset_) * rowHeight;
        draw->AddRectFilled(ImVec2(origin.x, yy), ImVec2(grid.x, yy + rowHeight),
                            light_ ? IM_COL32(226, 232, 240, 255) : IM_COL32(40, 59, 69, 255));
        draw->AddLine(ImVec2(origin.x, yy), ImVec2(origin.x + available.x, yy),
                      light_ ? IM_COL32(198, 208, 219, 255) : IM_COL32(56, 80, 88, 255));
        char name[32];
        std::snprintf(name, sizeof(name), "%s",
                      row < int(document_.channels.size()) ? document_.channels[row].name.c_str()
                                                           : "");
        draw->AddText(ImVec2(origin.x + 10, yy + 10),
                      light_ ? IM_COL32(52, 69, 89, 255) : IM_COL32(173, 194, 202, 255), name);
        if (row < int(document_.channels.size())) {
            auto &track = document_.channels[row];
            draw->AddText(ImVec2(origin.x + 10, yy + 31), IM_COL32(120, 157, 174, 255),
                          track.kind.c_str());
            if (row == int(channelIndex_))
                draw->AddRect(ImVec2(origin.x, yy), ImVec2(grid.x, yy + rowHeight),
                              IM_COL32(134, 185, 166, 255), 0.f, ImDrawFlags_None, 2.f);
            if (hovered && ImGui::IsMouseClicked(0) && mouse.x < grid.x - 32 && mouse.y > yy &&
                mouse.y < yy + rowHeight)
                channelIndex_ = row;
        }
        if (row < int(document_.channels.size())) {
            auto &track = document_.channels[row];
            draw->AddCircleFilled(ImVec2(grid.x - 16, yy + 20), 4,
                                  track.muted ? IM_COL32(90, 104, 111, 255)
                                              : IM_COL32(108, 202, 153, 255));
            if (hovered && ImGui::IsMouseClicked(0) && mouse.x < grid.x && mouse.x > grid.x - 32 &&
                mouse.y > yy && mouse.y < yy + rowHeight) {
                auto before = document_;
                stop();
                track.muted = !track.muted;
                changed(before);
            }
        }
    }
    double right = firstBeat_ + w / beatWidth_;
    for (int i = int(std::floor(firstBeat_)); i <= int(std::ceil(right)); ++i) {
        auto meter = meterAt(document_, i);
        float px = x(i);
        draw->AddLine(ImVec2(px, grid.y), ImVec2(px, origin.y + h), IM_COL32(63, 89, 102, 100));
    }
    double bar = meterAt(document_, firstBeat_).barStart;
    for (int n = 0; n < 2000 && bar <= right; ++n) {
        auto meter = meterAt(document_, bar + 1e-8);
        auto px = x(bar);
        draw->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + h), IM_COL32(92, 135, 151, 190));
        char label[32];
        std::snprintf(label, sizeof(label), "%d", meter.bar);
        draw->AddText(ImVec2(px + 5, origin.y + 5), IM_COL32(157, 183, 193, 255), label);
        double next = bar + meter.numerator * 4. / meter.denominator;
        for (auto &mark : document_.markers)
            if (mark.type == "meter" && mark.at.value() > bar + 1e-7 && mark.at.value() < next)
                next = mark.at.value();
        bar = next;
    }
    for (auto &point : document_.tempo) {
        float px = x(point.at.value());
        char label[32];
        std::snprintf(label, sizeof(label), "%.0f BPM", point.bpm);
        if (px >= grid.x && px < grid.x + w)
            draw->AddText(ImVec2(px + 5, origin.y + 12), IM_COL32(204, 175, 234, 255), label);
    }
    if(recordingPunchEnabled_)drawPunchRange(draw,ImVec2(grid.x,origin.y),w,h,ruler,firstBeat_,beatWidth_,punchInBeat_,punchOutBeat_);
    int hit = -1;
    draw->PushClipRect(grid, ImVec2(grid.x + w, origin.y + h), true);
    for (std::size_t i = 0; i < document_.clips.size(); ++i) {
        auto &clip = document_.clips[i];
        float left = x(clip.start.value()), rightX = x(clip.start.value() + clip.length.value()),
              top = grid.y + (clipRow(clip) - trackOffset_) * rowHeight + 3,
              bottom = top + rowHeight - 6;
        auto pat = std::find_if(document_.patterns.begin(), document_.patterns.end(),
                                [&](auto &p) { return p.id == clip.patternId; });
        if (pat == document_.patterns.end())
            continue;
        if (rightX < grid.x || left > grid.x + w)
            continue;
        bool selected = clipSelection_ == clip.id;
        auto color = clip.muted ? IM_COL32(72, 87, 96, 255)
                     : selected ? IM_COL32(133, 126, 205, 255)
                                : IM_COL32(78, 138, 123, 255);
        draw->AddRectFilled(ImVec2(left, top), ImVec2(rightX, bottom), color, 3);
        draw->AddRectFilled(ImVec2(left, top), ImVec2(rightX, top + 19),
                            clip.muted ? IM_COL32(94, 104, 112, 255) : IM_COL32(144, 195, 171, 255),
                            3);
        draw->AddText(ImGui::GetFont(), 13, ImVec2(left + 6, top + 2), IM_COL32(19, 43, 43, 255),
                      pat->name.c_str(), nullptr, 0, nullptr);
        std::vector<ClipNote> preview;
        try {
            preview = clipNotes(clip, *pat);
        } catch (const std::exception &e) {
            status_ = e.what();
        }
        for (auto &instance : preview) {
            auto &note = *instance.note;
            float a = left + float(instance.start) * beatWidth_,
                  b = left + float(instance.end) * beatWidth_;
            if (b < grid.x || a > grid.x + w)
                continue;
            double midi =
                69 + 12 * std::log2(note.pitch.hz(document_.referenceHz) / document_.referenceHz);
            float yy = top + 25 + float(std::clamp((84 - midi) / 48., 0., 1.)) * 20;
            draw->AddLine(ImVec2(a + 2, yy), ImVec2(std::max(a + 2, b - 2), yy),
                          IM_COL32(189, 229, 211, 210), 2);
        }
        if (clip.repeat) {
            for (double boundary = clip.loopLength.value(); boundary < clip.length.value();
                 boundary += clip.loopLength.value()) {
                float xx = left + float(boundary) * beatWidth_;
                draw->AddLine(ImVec2(xx, top + 19), ImVec2(xx, bottom),
                              IM_COL32(220, 227, 174, 180));
            }
        }
        if (hovered && mouse.x >= std::max(left, grid.x) && mouse.x < rightX && mouse.y >= top &&
            mouse.y <= bottom)
            hit = int(i);
    }
    draw->PopClipRect();
    double cursor = playbackBeat();
    float cx = x(cursor);
    if (cx >= grid.x && cx <= grid.x + w) {
        draw->AddLine(ImVec2(cx, origin.y), ImVec2(cx, origin.y + h), IM_COL32(242, 192, 98, 255),
                      2);
        draw->AddTriangleFilled(ImVec2(cx - 5, origin.y), ImVec2(cx + 5, origin.y),
                                ImVec2(cx, origin.y + 9), IM_COL32(242, 192, 98, 255));
    }
    if (document_.loopRange) {
        float a = std::max(grid.x, x(document_.loopStart.value())),
              b = std::min(grid.x + w, x(document_.loopEnd.value()));
        if (b > a)
            draw->AddRectFilled(ImVec2(a, origin.y), ImVec2(b, grid.y), IM_COL32(180, 145, 75, 80));
    }
    draw->PopClipRect();
    bool onRuler = hovered && mouse.x >= grid.x && mouse.y < grid.y;
    if (onRuler && ImGui::IsMouseClicked(1)) {
        rangeBefore_ = document_;
        rangeDragging_ = true;
        rangeAnchor_ = beatAt(mouse.x);
        stop();
    }
    if (rangeDragging_) {
        if (ImGui::IsMouseDown(1)) {
            double pos = beatAt(mouse.x);
            document_.loopStart = Beat::fromDouble(std::min(pos, rangeAnchor_));
            document_.loopEnd = Beat::fromDouble(std::max(pos, rangeAnchor_) + .25);
            document_.loopRange = true;
        } else {
            rangeDragging_ = false;
            loop_ = true;
            changed(rangeBefore_);
        }
    }
    if (hovered && ImGui::IsMouseClicked(0) && mouse.x >= grid.x && mouse.y < grid.y)
        setPlaybackCursor(beatAt(mouse.x));
    bool inGrid =
        hovered && mouse.x >= grid.x && mouse.y >= grid.y &&
        int((mouse.y - grid.y) / rowHeight) + trackOffset_ < int(document_.channels.size());
    if (ImGui::BeginDragDropTarget()) {
        if (auto *payload = ImGui::AcceptDragDropPayload("CW_ASSET")) {
            try {
                importAudioClip(pathFromUtf8(static_cast<const char *>(payload->Data)),
                                beatAt(mouse.x),
                                std::clamp(int((mouse.y - grid.y) / rowHeight), 0, 127));
            } catch (const std::exception &e) {
                status_ = e.what();
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (inGrid && hit >= 0 && ImGui::IsMouseDoubleClicked(0)) {
        auto &c = document_.clips[hit];
        patternIndex_ = std::find_if(document_.patterns.begin(), document_.patterns.end(),
                                     [&](auto &p) { return p.id == c.patternId; }) -
                        document_.patterns.begin();
        if (!c.channelId.empty()) {
            auto track = std::find_if(document_.channels.begin(), document_.channels.end(),
                                      [&](auto &t) { return t.id == c.channelId; });
            channelIndex_ = track - document_.channels.begin();
        } else if (!document_.patterns[patternIndex_].notes.empty()) {
            auto track =
                std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &t) {
                    return t.id == document_.patterns[patternIndex_].notes.front().channelId;
                });
            channelIndex_ = track - document_.channels.begin();
        }
        firstBeat_ = 0;
        noteSelection_.clear();
        playlistVisible_ = false;
        selected_.clear();
    } else if (inGrid && ImGui::IsMouseClicked(0)) {
        clipBefore_ = document_;
        stop();
        if (hit < 0) {
            Clip clip;
            clip.id = newId();
            int row = std::clamp(trackOffset_ + int((mouse.y - grid.y) / rowHeight), 0,
                                 int(document_.channels.size()) - 1);
            channelIndex_ = row;
            Pattern part;
            part.id = newId();
            part.name =
                document_.channels[row].name + " " + std::to_string(document_.patterns.size() + 1);
            document_.patterns.push_back(part);
            patternIndex_ = document_.patterns.size() - 1;
            clip.patternId = part.id;
            clip.channelId = document_.channels[row].id;
            clip.start = Beat::fromDouble(beatAt(mouse.x));
            clip.row = row;
            auto meter = meterAt(document_, clip.start.value());
            clip.length = Beat::fromDouble(meter.numerator * 4. / meter.denominator);
            document_.clips.push_back(clip);
            hit = int(document_.clips.size() - 1);
        } else if (ImGui::GetIO().KeyCtrl) {
            auto copy = document_.clips[hit];
            copy.id = newId();
            auto part = *std::find_if(document_.patterns.begin(), document_.patterns.end(),
                                      [&](auto &p) { return p.id == copy.patternId; });
            part.id = newId();
            for (auto &note : part.notes)
                note.id = newId();
            copy.patternId = part.id;
            document_.patterns.push_back(std::move(part));
            document_.clips.push_back(copy);
            hit = int(document_.clips.size() - 1);
        }
        auto &c = document_.clips[hit];
        clipSelection_ = c.id;
        clipDragStart_ = c.start.value();
        clipDragLength_ = c.length.value();
        clipDragRow_ = clipRow(c);
        clipDragX_ = mouse.x;
        clipDragY_ = mouse.y;
        clipResizing_ = mouse.x > x(c.start.value() + c.length.value()) - 9;
        clipDragging_ = true;
    }
    if (inGrid && hit >= 0 && ImGui::IsMouseClicked(1)) {
        auto before = document_;
        stop();
        document_.clips.erase(document_.clips.begin() + hit);
        changed(before);
        clipSelection_.clear();
    }
    if (clipDragging_) {
        auto found = std::find_if(document_.clips.begin(), document_.clips.end(),
                                  [&](auto &c) { return c.id == clipSelection_; });
        if (found != document_.clips.end() && ImGui::IsMouseDown(0)) {
            double delta = (mouse.x - clipDragX_) / beatWidth_;
            auto snap = [&](double value) {
                return document_.timeSnap && !ImGui::GetIO().KeyAlt ? std::round(value * 4) / 4
                                                                    : value;
            };
            if (clipResizing_)
                found->length = Beat::fromDouble(
                    std::clamp(snap(clipDragLength_ + delta), .25,
                               found->repeat ? found->loopLength.value() * 4096 : 1000000.));
            else {
                found->start = Beat::fromDouble(std::max(0., snap(clipDragStart_ + delta)));
                found->row =
                    std::clamp(clipDragRow_ + int(std::round((mouse.y - clipDragY_) / rowHeight)),
                               0, int(document_.channels.size()) - 1);
                auto target = document_.channels[found->row].id;
                if (target != found->channelId &&
                    (!found->channelId.empty() || found->row != clipDragRow_)) {
                    auto part = std::find_if(document_.patterns.begin(), document_.patterns.end(),
                                             [&](auto &p) { return p.id == found->patternId; });
                    if (std::count_if(document_.clips.begin(), document_.clips.end(), [&](auto &c) {
                            return c.patternId == found->patternId;
                        }) > 1) {
                        auto copy = *part;
                        copy.id = newId();
                        for (auto &n : copy.notes)
                            n.id = newId();
                        found->patternId = copy.id;
                        document_.patterns.push_back(std::move(copy));
                        part = document_.patterns.end() - 1;
                    }
                    found->channelId = target;
                    for (auto &n : part->notes)
                        n.channelId = target;
                }
            }
        }
        if (!ImGui::IsMouseDown(0)) {
            clipDragging_ = false;
            changed(clipBefore_);
        }
    }
    if (hovered && ImGui::GetIO().MouseWheel) {
        if (ImGui::GetIO().KeyCtrl)
            beatWidth_ =
                std::clamp(beatWidth_ * std::pow(1.15f, ImGui::GetIO().MouseWheel), 20.f, 180.f);
        else if (ImGui::GetIO().KeyShift)
            firstBeat_ = std::max(0.f, firstBeat_ - ImGui::GetIO().MouseWheel * 2);
        else
            trackOffset_ = std::clamp(trackOffset_ - int(ImGui::GetIO().MouseWheel), 0,
                                      std::max(0, int(document_.channels.size()) - 1));
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderFloat("##playlist-scroll", &firstBeat_, 0, 256, "%.1f beats");
    if (automationVisible_)
        automationPanel();
    ImGui::End();
}
} // namespace cw
