// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/IInstrument.h"
#include <map>
#include <algorithm>
#include <string_view>
#include <span>
namespace cw {
// Build once per Clip, rather than scanning every Pattern event per note.
class MasterPitchTimeline {
    std::map<std::pair<std::string_view,unsigned>,std::vector<const Pattern::MasterPitchEvent *>> groups_;
public:
    MasterPitchTimeline(const Pattern &pattern,const Clip &clip){
        for(const auto &e:pattern.masterPitch)if(clip.includesChannel(e.channelId))groups_[{clip.channelId.empty()?std::string_view(e.channelId):std::string_view(clip.channelId),e.midiChannel}].push_back(&e);
    }
    std::span<const Pattern::MasterPitchEvent *const> at(std::string_view channel,unsigned midiChannel) const {
        const auto found=groups_.find({channel,midiChannel});return found==groups_.end()?std::span<const Pattern::MasterPitchEvent *const>{}:found->second;
    }
};
class MasterExpressionTimeline {
    using Streams=std::array<std::vector<const Pattern::MasterExpressionEvent *>,2>;
    std::map<std::pair<std::string_view,unsigned>,Streams> groups_;
public:
    MasterExpressionTimeline(const Pattern &pattern,const Clip &clip){
        for(const auto &e:pattern.masterExpression)if(clip.includesChannel(e.channelId))groups_[{clip.channelId.empty()?std::string_view(e.channelId):std::string_view(clip.channelId),e.midiChannel}][e.brightness].push_back(&e);
    }
    std::span<const Pattern::MasterExpressionEvent *const> at(std::string_view channel,unsigned midiChannel,bool brightness)const{
        const auto found=groups_.find({channel,midiChannel});return found==groups_.end()?std::span<const Pattern::MasterExpressionEvent *const>{}:found->second[brightness];
    }
};
class MidiProgramTimeline {
    struct Point {double at;MidiProgramSelection selection;const MidiControlEvent *event=nullptr;std::uint64_t order=0;};
    struct Group {MidiProgramSelection initial;std::vector<Point> points;std::vector<const MidiControlEvent*> captured;bool captureValid=false,plugin=false;};
    std::map<std::pair<std::string_view,unsigned>,Group> groups_;
    std::string_view captureId_;
    static void bank(unsigned &pending,const MidiControlEvent &e){if(e.controller==0)pending=(pending&127)|(e.value<<7);else if(e.controller==32)pending=(pending&16256)|e.value;}
    struct Selection {MidiProgramSelection value;const MidiControlEvent *event=nullptr;};
    const Group *group(std::string_view channel,unsigned midiChannel)const{
        const auto found=groups_.find({channel,midiChannel});return found==groups_.end() || found->second.points.size()==1?nullptr:&found->second;
    }
    Selection select(const Group &g,const Note &note)const{
        if(g.captureValid && note.midiOrder && note.midiCaptureId==captureId_ && note.midiOrderAt==note.start){
            const auto key=std::pair{note.start.value(),note.midiOrder};
            const auto it=std::lower_bound(g.points.begin(),g.points.end(),key,[](const auto &p,const auto &value){return p.at<value.first || (p.at==value.first && p.order<value.second);});const auto &p=*(it-1);return {p.selection,p.event};
        }
        const auto it=std::upper_bound(g.points.begin(),g.points.end(),note.start.value(),[](double value,const auto &p){return value<p.at;});const auto &p=*(it-1);return {p.selection,p.event};
    }
public:
    MidiProgramTimeline(const Document &d,const Pattern &pattern,const Clip &clip):captureId_(pattern.midiCaptureId){
        for(const auto &e:pattern.midiControls){if(!clip.includesChannel(e.channelId) || e.consumed || (e.kind==MidiControlKind::Controller && e.controller!=0 && e.controller!=32))continue;const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==id;});if(c==d.channels.end() || (c->kind!="sf2" && c->kind!="clap" && c->kind!="vst3"))continue;
            auto [it,created]=groups_.try_emplace({c->id,e.midiChannel});auto &group=it->second;
            if(created){group.plugin=c->kind!="sf2";group.initial={group.plugin?0:unsigned(c->bank),group.plugin?0:unsigned(c->preset)};group.points.push_back({-1,group.initial});}
            group.captured.push_back(&e);
        }
        for(auto &[key,g]:groups_){
            g.captureValid=!captureId_.empty() && std::all_of(g.captured.begin(),g.captured.end(),[](const auto *e){return e->order && e->orderAt==e->at;});
            // One chronological history serves recorded and newly drawn notes.
            // Capture order resolves equal-time commands only; it cannot move a
            // future Program before a note at an earlier musical position.
            std::stable_sort(g.captured.begin(),g.captured.end(),[&g](const auto *a,const auto *b){return a->at.value()<b->at.value() || (a->at==b->at && g.captureValid && a->order<b->order);});
            unsigned pending=g.initial.bank;
            for(const auto *e:g.captured)if(e->kind==MidiControlKind::ProgramChange)g.points.push_back({e->at.value(),{pending,e->controller},e,e->order});else bank(pending,*e);
        }
    }
    std::optional<MidiProgramSelection> at(std::string_view channel,const Note &note)const{
        const auto *g=group(channel,note.midiChannel);return g && !g->plugin?std::optional(select(*g,note).value):std::nullopt;
    }
    bool pluginControlled(std::string_view channel,unsigned midiChannel)const{const auto *g=group(channel,midiChannel);return g && g->plugin;}
    const MidiControlEvent *eventAt(std::string_view channel,const Note &note)const{const auto *g=group(channel,note.midiChannel);return g?select(*g,note).event:nullptr;}
};
}
