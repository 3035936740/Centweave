// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <cstdio>
namespace cw {
bool AppShell::editMidiEvents(const std::function<void(Pattern &)> &edit) {
    if(midiTake_ || recorder_ || pluginTake_ || exportFuture_.valid())return false;
    try{
        auto before=document_,next=before;
        edit(next.patterns.at(patternIndex_));
        auto &pattern=next.patterns[patternIndex_];
        const auto earlier=[](const auto &a,const auto &b){return a.at.value()<b.at.value();};
        std::stable_sort(pattern.midiControls.begin(),pattern.midiControls.end(),earlier);
        std::stable_sort(pattern.midiSysEx.begin(),pattern.midiSysEx.end(),earlier);
        validate(next);
        document_=std::move(next);changed(std::move(before));midiEventError_.clear();
        return true;
    }catch(const std::exception &e){midiEventError_=e.what();return false;}
}
void AppShell::midiEventPanel() {
    auto f=dialog("midi-events",L("MIDI event editor"),midiEventsOpen_,680);
    if(f){
        const bool busy=midiTake_ || recorder_ || pluginTake_ || exportFuture_.valid();
        std::vector<std::string> patterns;
        std::vector<std::size_t> indices;
        int selectedPattern = 0;
        for (std::size_t i = 0; i < document_.patterns.size(); ++i) {
            if (document_.patterns[i].arrangementOnly && i != patternIndex_) continue;
            if (i == patternIndex_) selectedPattern = int(indices.size());
            patterns.push_back(document_.patterns[i].name);
            indices.push_back(i);
        }
        if(f->combo(L("Pattern"),selectedPattern,patterns)){patternIndex_=indices[std::size_t(selectedPattern)];midiEventSelected_.clear();midiEventPage_=0;}
        if(midiEventDraft_ && midiEventDraftPattern_!=document_.patterns[patternIndex_].id)midiEventDraft_.reset();
        f->dim(L("Timing is relative to this pattern; clip trims and instrument overrides still apply."));
        if(busy)f->warning(L("Stop recording or export before editing MIDI events."));
        auto &pattern=document_.patterns[patternIndex_];
        const auto selectView=[&](bool sysEx){
            midiEventSysExView_=sysEx;
            midiEventPage_=0;
            midiEventSelected_.clear();
            midiEventDraft_.reset();
            midiEventError_.clear();
        };
        if(midiEventSysExView_ && pattern.midiSysEx.empty())selectView(false);
        if(!pattern.midiSysEx.empty()){
            int view=midiEventSysExView_?1:0;
            if(f->combo(L("MIDI event list"),view,{L("CC / Program"),"SysEx"}))selectView(view==1);
        }
        const auto pageBounds=[&](std::size_t count){
            constexpr std::size_t pageSize=8;
            const int pages=std::max(1,int((count+pageSize-1)/pageSize));
            midiEventPage_=std::clamp(midiEventPage_,0,pages-1);int page=midiEventPage_+1;
            if(f->integer(L("Event page"),page,1,pages))midiEventPage_=page-1;
            f->separator();
            const auto first=std::size_t(midiEventPage_)*pageSize;
            return std::pair{first,std::min(count,first+pageSize)};
        };
        const auto drawSysEx=[&]{
            auto &events=pattern.midiSysEx;
            const auto [first,last]=pageBounds(events.size());
            const auto findTrack=[&](const std::string &id){
                return std::find_if(document_.channels.begin(),document_.channels.end(),[&](const auto &c){return c.id==id;});
            };
            const auto detail=[](const auto &bytes,std::size_t limit){
                std::string text;
                constexpr char hex[]="0123456789ABCDEF";
                for(const auto byte:std::span(bytes).first(std::min(limit,bytes.size()))){
                    if(!text.empty())text+=' ';
                    text+=hex[byte>>4];
                    text+=hex[byte&15];
                }
                if(bytes.size()>limit)text+=" ...";
                return text;
            };
            for(auto i=first;i<last;++i){
                const auto &event=events[i];
                const auto track=findTrack(event.channelId);
                char text[80];std::snprintf(text,sizeof(text),"%zu | %.4f | SysEx | ",i+1,event.at.value());
                const auto label=std::string(text)+detail(event.bytes,5)+" | "+
                    (track==document_.channels.end()?event.channelId:track->name);
                gui::Gui::Scope scope(g(),event.id);
                if(f->selectable(label,event.id==midiEventSelected_))midiEventSelected_=event.id;
            }
            const auto selected=std::find_if(events.begin(),events.end(),[&](const auto &e){return e.id==midiEventSelected_;});
            if(selected==events.end())return;
            const auto &packet=*selected;
            gui::Gui::Scope scope(g(),packet.id);
            f->separator();
            f->valueRow(L("SysEx message length"),std::to_string(packet.bytes.size())+" B");
            f->wrapped(detail(packet.bytes,24));
            f->dim(L("SysEx needs a compatible plugin; MIDI export preserves source channels on isolated ports."));
            f->pushDisabled(busy);
            double at=packet.at.value();
            const bool moved=f->number(L("Pattern beat"),at,0,1000000,.25,"%.6f");
            std::vector<std::string> channels;
            const auto track=findTrack(packet.channelId);
            int target=track==document_.channels.end()?0:int(track-document_.channels.begin());
            for(const auto &channel:document_.channels)channels.push_back(channel.name);
            const bool rerouted=f->combo(L("Event track"),target,channels);
            const bool remove=f->button(L("Delete MIDI event"),gui::ButtonStyle::Danger);
            f->popDisabled();
            const auto selectedId=[&](const auto &event){return event.id==midiEventSelected_;};
            if(remove){
                if(editMidiEvents([&](Pattern &p){std::erase_if(p.midiSysEx,selectedId);}))
                    midiEventSelected_.clear();
            }else if(moved || rerouted){
                const auto movedAt=moved?Beat::fromDouble(at):packet.at;
                const auto &targetId=rerouted?document_.channels[std::size_t(target)].id:packet.channelId;
                if(movedAt==packet.at && targetId==packet.channelId)return;
                if(editMidiEvents([&](Pattern &p){
                    const auto event=std::find_if(p.midiSysEx.begin(),p.midiSysEx.end(),selectedId);
                    if(event==p.midiSysEx.end())return;
                    event->at=movedAt;
                    event->channelId=targetId;
                    event->order=0;
                    event->orderAt={};
                })){
                    const auto &edited=document_.patterns[patternIndex_].midiSysEx;
                    midiEventPage_=int(std::find_if(edited.begin(),edited.end(),selectedId)-edited.begin())/8;
                }
            }
        };
        if(midiEventSysExView_)drawSysEx();
        else{
            f->pushDisabled(busy);
            auto add=[&](MidiControlKind kind){
                const bool program=kind==MidiControlKind::ProgramChange;
                midiEventDraft_=MidiControlEvent{newId(),Beat{},document_.channels[channelIndex_].id,0,
                                                 program?0u:7u,program?0u:100u,false,kind};
                midiEventDraftPattern_=document_.patterns[patternIndex_].id;
                midiEventError_.clear();
            };
            if(f->button(L("Add CC event")))add(MidiControlKind::Controller);
            f->sameLine();if(f->button(L("Add Program event")))add(MidiControlKind::ProgramChange);
            f->popDisabled();
            const auto [first,last]=pageBounds(pattern.midiControls.size());
            if(pattern.midiControls.empty())f->dim(L("No MIDI events in this pattern."));
            for(auto i=first;i<last;++i){
                const auto &event=pattern.midiControls[i];
                const auto channel=std::find_if(document_.channels.begin(),document_.channels.end(),[&](const auto &c){return c.id==event.channelId;});
                char text[160];std::snprintf(text,sizeof(text),"%zu | %.4f | Ch%u | %s %u",i+1,event.at.value(),event.midiChannel+1,L(event.kind==MidiControlKind::ProgramChange?"Program Change":"CC event"),event.controller);
                const auto label=std::string(text)+(event.kind==MidiControlKind::Controller?" = "+std::to_string(event.value):"")+" | "+(channel==document_.channels.end()?event.channelId:channel->name);
                gui::Gui::Scope scope(g(),event.id);
                if(f->selectable(label,!midiEventDraft_ && event.id==midiEventSelected_)){
                    midiEventDraft_.reset();
                    midiEventSelected_=event.id;
                }
            }
            auto found=std::find_if(pattern.midiControls.begin(),pattern.midiControls.end(),[&](const auto &e){return e.id==midiEventSelected_;});
            const bool inserting=midiEventDraft_.has_value();
            if(inserting || found!=pattern.midiControls.end()){
                auto draft=inserting?*midiEventDraft_:*found;
                gui::Gui::Scope scope(g(),draft.id);
                f->separator();f->pushDisabled(busy);
                bool edited=false;double at=draft.at.value();int source=int(draft.midiChannel)+1,number=int(draft.controller),value=int(draft.value),kind=int(draft.kind);
                std::vector<std::string> channels;int target=0;
                for(std::size_t i=0;i<document_.channels.size();++i){channels.push_back(document_.channels[i].name);if(document_.channels[i].id==draft.channelId)target=int(i);}
                if(f->number(L("Pattern beat"),at,0,1000000,.25,"%.6f")){
                    draft.at=Beat::fromDouble(at);draft.order=0;draft.orderAt={};edited=true;
                }
                if(f->combo(L("Event track"),target,channels)){draft.channelId=document_.channels[std::size_t(target)].id;edited=true;}
                if(f->integer(L("Event MIDI channel"),source,1,16)){draft.midiChannel=unsigned(source-1);edited=true;}
                if(f->combo(L("Event type"),kind,{L("CC event"),L("Program Change")})){
                    draft.kind=MidiControlKind(kind);if(draft.kind==MidiControlKind::ProgramChange){draft.value=0;draft.consumed=false;}edited=true;
                }
                if(f->integer(L(draft.kind==MidiControlKind::ProgramChange?"Program number (0-127)":"Controller number"),number,0,127)){draft.controller=unsigned(number);edited=true;}
                if(draft.kind==MidiControlKind::Controller){
                    if(f->integer(L("Value"),value,0,127)){draft.value=unsigned(value);edited=true;}
                    bool send=!draft.consumed;if(f->checkbox(L("Send during playback"),send)){draft.consumed=!send;edited=true;}
                    if(draft.consumed)f->dim(L("This event is already reflected in recorded note expression."));
                }
                if(inserting){
                    midiEventDraft_=draft;
                    const bool insert=f->button(L("Insert MIDI event"),gui::ButtonStyle::Accent);
                    f->sameLine();
                    if(f->button(L("Cancel"))){
                        midiEventDraft_.reset();
                        midiEventError_.clear();
                    }else if(insert && editMidiEvents([&](Pattern &p){p.midiControls.push_back(draft);})){
                        midiEventSelected_=draft.id;
                        midiEventDraft_.reset();
                        const auto &events=document_.patterns[patternIndex_].midiControls;
                        const auto at=std::find_if(events.begin(),events.end(),[&](const auto &event){return event.id==draft.id;});
                        if(at!=events.end())midiEventPage_=int(at-events.begin())/8;
                    }
                }else if(f->button(L("Delete MIDI event"),gui::ButtonStyle::Danger)){
                    if(editMidiEvents([&](Pattern &p){std::erase_if(p.midiControls,[&](const auto &e){return e.id==draft.id;});}))
                        midiEventSelected_.clear();
                }else if(edited){
                    editMidiEvents([&](Pattern &p){
                        const auto event=std::find_if(p.midiControls.begin(),p.midiControls.end(),[&](const auto &e){return e.id==draft.id;});
                        if(event!=p.midiControls.end())*event=draft;
                    });
                }
                f->popDisabled();
            }
        }
        if(!midiEventError_.empty())f->warning(L(midiEventError_.c_str()));
        if(pluginFailure_ && nativeMidiFailure_){
            f->separator();f->dim(L("Repair the MIDI events, then retry playback. The original take is retained."));
            if(midiHistoryQuarantined_)f->dim(L("Input disconnected for repair. Reconnect to start a new input session."));
            f->pushDisabled(busy);
            if(f->button(L("Retry repaired playback"),gui::ButtonStyle::Accent)){
                reloadPlugins();
                if(playing_)midiEventError_.clear();else midiEventError_=status_;
            }
            f->popDisabled();
        }
    }
    endDialog("midi-events",f);
    if(!midiEventsOpen_)midiEventDraft_.reset();
}
} // namespace cw
