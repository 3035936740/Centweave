// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/NotePreviewIndex.h"
#include <iostream>
#include <random>
#ifdef CW_PREVIEW_ALLOCATION_TRACE
#include "../tools/RealtimeAllocationTrace.h"
#endif
int main(){
    try{
        auto check=[](bool okay,const char *message){if(!okay)throw std::runtime_error(message);};
        cw::NotePreviewIndex index;std::vector<cw::Note> notes;double reference=440;
        for(double invalid:{0.,-1.,double(INFINITY),double(NAN)}){
            bool rejected=false;try{index.sync(notes,invalid);}catch(const std::invalid_argument &){rejected=true;}
            check(rejected,"Empty preview accepted invalid reference");
        }
        std::mt19937 random(61725);
        auto verify=[&]{
            index.sync(notes,reference);check(!index.sync(notes,reference),"Unchanged preview rebuilt");
            double maxEnd=0;for(const auto &n:notes)maxEnd=std::max(maxEnd,n.start.value()+n.duration.value());
            check(maxEnd==index.maxEnd(),"Preview extent differs from linear reference");
            for(unsigned ch=0;ch<34;++ch){
                const auto id="channel-"+std::to_string(ch);const auto *actual=index.channel(id);
                std::vector<cw::NotePreviewIndex::Entry> expected;float low=1e9f,high=-1e9f;
                for(const auto &n:notes)if(n.channelId==id){
                    const float key=float(69+12*std::log2(std::max(1e-6,n.pitch.hz(reference))/reference));
                    low=std::min(low,key);high=std::max(high,key);
                    expected.push_back({n.start.value(),n.start.value()+n.duration.value(),key});
                }
                check(bool(actual)==!expected.empty(),"Missing/extra channel preview");
                if(!actual)continue;
                check(actual->low==low && actual->high==high && actual->notes.size()==expected.size(),"Preview pitch bounds differ");
                for(std::size_t i=0;i<expected.size();++i)check(actual->notes[i].start==expected[i].start && actual->notes[i].end==expected[i].end && actual->notes[i].key==expected[i].key,"Preview position or original draw order changed");
            }
        };
        verify();
        for(unsigned i=0;i<3000;++i){
            cw::Note n;n.id=std::to_string(i);n.channelId="channel-"+std::to_string(random()%32);
            n.start=cw::Beat(int(random()%300)-50,7);n.duration=cw::Beat(random()%70,9);
            n.pitch=i%2?cw::Pitch::relative(int(random()%8000)-4000):cw::Pitch{cw::PitchBinding::AbsoluteHz,double(random()%20000+1),{}};
            notes.push_back(n);
        }
        verify();const auto original=notes;
        const auto *storage=index.channel(notes[20].channelId)->notes.data();
        notes[20].pitch.value+=.001;check(index.sync(notes,reference),"Pitch edit was not detected");
        check(index.channel(notes[20].channelId)->notes.data()==storage,"Single pitch edit rebuilt channel storage");verify();
        notes[20].start=cw::Beat(10000);notes[20].duration=cw::Beat(0);verify();
        notes[20].start=cw::Beat(-10000);verify(); // Decreasing the old maximum.
        notes[20].start=cw::Beat(123,7);notes[20].duration=cw::Beat(10,9);verify();
        notes[20].pitch.value=13.25;verify();notes[20].pitch.binding=cw::PitchBinding::RelativeToReference;verify();
        notes[20].channelId="channel-33";verify();reference=432;verify();
        std::reverse(notes.begin(),notes.end());verify();notes.erase(notes.begin()+30);verify();
        notes=original;reference=440;verify(); // Undo, replacing project/vector.
        notes[0].id="renamed";notes[0].velocity=.1;notes[0].glideCents=37;
        notes[0].pressureCurve.push_back({cw::Beat(0),.3,false});notes[0].pitch.exactRatio=cw::Ratio{"3","2"};
        check(!index.sync(notes,reference),"Non-preview data invalidated geometry");verify();
        auto bad=notes;bad.front().pitch.value+=.1;bad.back().pitch.value=0;bad.back().pitch.binding=cw::PitchBinding::AbsoluteHz;
        bool rejected=false;try{index.sync(bad,reference);}catch(const std::invalid_argument &){rejected=true;}
        check(rejected && !index.sync(notes,reference),"Failed rebuild changed existing preview");verify();
        rejected=false;try{index.sync(notes,0);}catch(const std::invalid_argument &){rejected=true;}
        check(rejected && !index.sync(notes,reference),"Invalid reference replaced cached preview");
        notes.clear();verify();check(!index.channel("channel-0"),"Cleared project retained preview");
        // Long UUIDs use heap-backed strings. Exercise both prefetch distances,
        // table regrouping and independent copied/moved index ownership.
        for(unsigned count:{0u,1u,7u,8u,31u,32u,33u,4096u,100000u}){
            std::vector<cw::Note> source(count);
            const std::array<std::string,3> ids{"9af59233-cb6b-4a68-8dec-a0db4fae5297","56c38851-5fa8-4d6e-94b3-32e32af68cd8","f4d6334e-1822-484b-b599-3b91ccf8b333"};
            for(unsigned i=0;i<count;++i){auto &n=source[i];n.start=cw::Beat(i,7);n.duration=cw::Beat(3,5);n.pitch.value=431+i%50;n.channelId=ids[i%3];}
            cw::NotePreviewIndex original;
#ifdef CW_PREVIEW_ALLOCATION_TRACE
            cw::probe::Allocations buildAllocations;
            cw::probe::enter(&buildAllocations);
            try{original.sync(source,440);}catch(...){cw::probe::leave();throw;}
            cw::probe::leave();
            if(count==100000){
                check(buildAllocations.allocations<1024,"UUID preview allocated per-note channel copies");
                cw::probe::Allocations warmAllocations;cw::probe::enter(&warmAllocations);
                const auto rebuilt=original.sync(source,440);cw::probe::leave();
                check(!rebuilt && !warmAllocations.allocations && !warmAllocations.deallocations,"Unchanged UUID scan allocated or rebuilt");
                std::cout<<"UUID_PREVIEW_BUILD allocations="<<buildAllocations.allocations<<" bytes="<<buildAllocations.bytes<<" warmNewDelete=0\n";
            }
#else
            original.sync(source,440);
#endif
            auto compare=[&](const cw::NotePreviewIndex &target){
                for(const auto &id:ids){const auto *channel=target.channel(id);std::size_t at=0;float low=1e9f,high=-1e9f;
                    for(const auto &n:source)if(n.channelId==id){check(channel && at<channel->notes.size(),"UUID channel missing");const auto &actual=channel->notes[at++];const auto key=float(69+12*std::log2(n.pitch.hz(440)/440));check(actual.start==n.start.value() && actual.end==n.start.value()+n.duration.value() && actual.key==key,"UUID geometry differs from authority");low=std::min(low,key);high=std::max(high,key);}
                    check(bool(channel)==(at!=0),"Unexpected UUID channel");if(channel)check(channel->notes.size()==at && channel->low==low && channel->high==high,"UUID channel bounds differ");
                }
            };
            compare(original);check(!original.sync(source,440),"UUID cache did not reuse unchanged authority");
            auto copied=original;cw::NotePreviewIndex assigned;assigned=original;auto moved=std::move(copied);original.sync({},442);compare(moved);compare(assigned);
            if(count){source.back().channelId=ids[0];source.front().pitch.value=564.707394928;source.back().duration=cw::Beat(7,3);moved.sync(source,440);compare(moved);
                auto bad=source;bad.back().pitch.value=0;bool failed=false;try{moved.sync(bad,440);}catch(const std::invalid_argument &){failed=true;}
                check(failed && !moved.sync(source,440),"Failed UUID update changed cached authority");compare(moved);
            }
        }
        std::cout<<"PASS preview index: 32 channels, linear geometry/order, edits, tuning, undo and atomic rebuild\n";return 0;
    }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
}
