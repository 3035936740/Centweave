// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
namespace cw {
// GUI-owned interval index. Synchronization checks actual time data, so edits,
// undo, project replacement and in-place drags cannot leave stale intervals.
class NoteTimeIndex {
    struct Entry {double start,end,maxEnd;std::size_t index;};
    std::vector<std::pair<double,double>> times_;
    std::vector<Entry> entries_;
    static double augment(std::vector<Entry> &v,std::size_t lo,std::size_t hi) {
        if(lo==hi)return -INFINITY;
        const auto mid=lo+(hi-lo)/2;
        v[mid].maxEnd=std::max({v[mid].end,augment(v,lo,mid),augment(v,mid+1,hi)});
        return v[mid].maxEnd;
    }
    void find(std::size_t lo,std::size_t hi,double begin,double end,std::vector<std::size_t> &out) const {
        if(lo==hi)return;
        const auto mid=lo+(hi-lo)/2;const auto &e=entries_[mid];
        if(e.maxEnd<begin)return;
        find(lo,mid,begin,end,out);
        if(e.start>end)return;
        if(e.end>=begin)out.push_back(e.index);
        find(mid+1,hi,begin,end,out);
    }
public:
    bool sync(const std::vector<Note> &notes) {
        bool same=notes.size()==times_.size();
        if(same)for(std::size_t i=0;i<notes.size();++i) {
            const double start=notes[i].start.value(),end=start+notes[i].duration.value();
            if(times_[i]!=std::pair{start,end}){same=false;break;}
        }
        if(same)return false;
        std::vector<std::pair<double,double>> times;std::vector<Entry> entries;
        times.reserve(notes.size());entries.reserve(notes.size());
        for(std::size_t i=0;i<notes.size();++i){
            const double start=notes[i].start.value(),end=start+notes[i].duration.value();
            if(!std::isfinite(start) || !std::isfinite(end) || end<start)throw std::runtime_error("Invalid note interval");
            times.emplace_back(start,end);entries.push_back({start,end,end,i});
        }
        std::sort(entries.begin(),entries.end(),[](const auto &a,const auto &b){return a.start<b.start;});
        augment(entries,0,entries.size());times_.swap(times);entries_.swap(entries);return true;
    }
    std::vector<std::size_t> query(double begin,double end) const {
        std::vector<std::size_t> result;
        if(!std::isfinite(begin) || !std::isfinite(end) || begin>end)return result;
        find(0,entries_.size(),begin,end,result);
        // Original ordering determines overlapping-note drawing and hit testing.
        std::sort(result.begin(),result.end());return result;
    }
    // Point-like editors (velocity handles) need starts, not every sustained
    // interval crossing the cursor. Reuse the existing sorted time geometry.
    std::vector<std::size_t> queryStarts(double begin,double end) const {
        std::vector<std::size_t> result;
        if(!std::isfinite(begin) || !std::isfinite(end) || begin>end)return result;
        const auto first=std::lower_bound(entries_.begin(),entries_.end(),begin,[](const auto &e,double t){return e.start<t;});
        const auto last=std::upper_bound(first,entries_.end(),end,[](double t,const auto &e){return t<e.start;});
        result.reserve(std::size_t(last-first));for(auto it=first;it!=last;++it)result.push_back(it->index);
        std::sort(result.begin(),result.end());return result;
    }

    template<class Match>
    std::optional<double> startAtOrBefore(double beat, Match matches) const {
        auto it = std::upper_bound(entries_.begin(), entries_.end(), beat,
                                   [](double time, const Entry &entry) { return time < entry.start; });
        while (it != entries_.begin()) {
            --it;
            if (matches(it->index)) return it->start;
        }
        return {};
    }

    template<class Match>
    std::optional<double> nextStartAfter(double beat, Match matches) const {
        auto it = std::upper_bound(entries_.begin(), entries_.end(), beat,
                                   [](double time, const Entry &entry) { return time < entry.start; });
        for (; it != entries_.end(); ++it)
            if (matches(it->index)) return it->start;
        return {};
    }
};
}
