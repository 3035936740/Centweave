// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Model.h"
#include <algorithm>

namespace cw {
inline int firstFreeArrangementRow(const Document &document) {
    std::array<bool, Clip::maxRow + 1> used{};
    for(const auto &clip : document.clips)used[std::size_t(clip.row)] = true;
    for(const auto &lane : document.automation)
        if(!lane.outsideArrangement && lane.arrangementRow && !lane.points.empty())used[std::size_t(*lane.arrangementRow)] = true;
    if(!document.tempoOutsideArrangement && document.tempoAutomationRow && !document.tempo.empty())used[std::size_t(*document.tempoAutomationRow)] = true;
    const auto available = std::ranges::find(used, false);
    return available == used.end() ? Clip::maxRow : int(available - used.begin());
}

struct ArrangementAutomationRows {
    std::optional<int> tempo;
    std::vector<std::optional<int>> lanes;
};
inline ArrangementAutomationRows arrangementAutomationRows(const Document &document) {
    int next=0;
    for(const auto &clip : document.clips)next=std::max(next,clip.row+1);
    std::array<bool,Clip::maxRow+1> occupied{};
    if(!document.tempoOutsideArrangement && document.tempoAutomationRow)occupied[std::size_t(*document.tempoAutomationRow)]=true;
    for(const auto &lane : document.automation)
        if(!lane.outsideArrangement && lane.arrangementRow)occupied[std::size_t(*lane.arrangementRow)]=true;
    const auto row = [&](std::optional<int> explicitRow) -> std::optional<int> {
        if(explicitRow)return explicitRow;
        while(next<=Clip::maxRow && occupied[std::size_t(next)])++next;
        if(next>Clip::maxRow)return {};
        return next++;
    };
    ArrangementAutomationRows result;
    if(!document.tempoOutsideArrangement && !document.tempo.empty())result.tempo=row(document.tempoAutomationRow);
    for(const auto &lane : document.automation)
        result.lanes.push_back((lane.outsideArrangement || lane.points.empty())?std::nullopt:row(lane.arrangementRow));
    return result;
}
inline void pinArrangementAutomationRows(Document &document) {
    const auto rows=arrangementAutomationRows(document);
    if(rows.tempo)document.tempoAutomationRow=rows.tempo;
    for(std::size_t i=0;i<rows.lanes.size();++i)
        if(rows.lanes[i])document.automation[i].arrangementRow=rows.lanes[i];
}

template<class Remap>
void remapArrangementRows(Document &document, Remap remap) {
    for(auto &track : document.arrangementTracks)track.row=remap(track.row);
    std::ranges::sort(document.arrangementTracks,{},&ArrangementTrackEntry::row);
    for(auto &clip : document.clips)clip.row = remap(clip.row);
    for(auto &lane : document.automation)
        if(!lane.outsideArrangement && lane.arrangementRow)*lane.arrangementRow = remap(*lane.arrangementRow);
    if(!document.tempoOutsideArrangement && document.tempoAutomationRow)*document.tempoAutomationRow = remap(*document.tempoAutomationRow);
    for(auto &row:document.arrangementSoloRows)row=remap(row);
    std::ranges::sort(document.arrangementSoloRows);
}
inline void moveArrangementRow(Document &document, int from, int to) {
    const auto low = std::min(from,to), high = std::max(from,to);
    remapArrangementRows(document,[&](int row) {
        if(row == from)return to;
        if(row < low || row > high)return row;
        return row + (from < to ? -1 : 1);
    });
}
} // namespace cw
