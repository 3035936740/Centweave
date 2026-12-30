// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/PianoNoteTools.h"
#include "core/NoteSlice.h"
#include "core/Fjs.h"
#include "core/NoteSlides.h"
#include <algorithm>
#include <iterator>
#include <limits>
#include <map>
#include <numbers>
#include <random>
#include <set>
#include <tuple>
#include <unordered_map>

namespace cw {
namespace {
constexpr double minLength=.000002;
constexpr std::size_t maxGenerated=20000;

double endOf(const Note &note) {return note.start.value()+note.duration.value();}
void resize(Note &note,double length) {note.duration=Beat::fromDouble(std::max(minLength,length));}
void retune(Note &note,double hz,double reference) {
    if(std::abs(hzToCents(hz,note.pitch.hz(reference)))<1e-7)return;
    note.pitch.value=note.pitch.binding==PitchBinding::AbsoluteHz?hz:std::log2(hz/reference);
    note.pitch.exactRatio.reset();
}
void newAttack(Note &note) {
    note.id=newId();
    note.midiOrder=note.midiOffOrder=0;
    note.midiOrderAt=note.midiOffOrderAt={};
    note.midiKeyRelease.reset();
    note.midiCaptureId.clear();
    note.slide.reset();
    note.pitchLinks.clear();
    note.pitchLinkAnchor=false;
}
double cycle(double position,int shape){
    const auto fraction=position-std::floor(position);
    switch(shape){
    case 1:return 1.-4.*std::abs(fraction-.5);
    case 2:return fraction<.5?1.:-1.;
    case 3:return 2.*fraction-1.;
    default:return std::sin(2.*std::numbers::pi*fraction);
    }
}
void transformLevels(Note &note,PianoNoteProperty property,const auto &map) {
    const auto normalized=[&](double value){return std::clamp(map(value),0.,1.);};
    const auto expression=[&](auto &curve,double idle){
        if(curve.empty())curve.push_back({{},idle});
        for(auto &point:curve)point.value=normalized(point.value);
    };
    switch(property){
    case PianoNoteProperty::Velocity:note.velocity=normalized(note.velocity);break;
    case PianoNoteProperty::Pan:note.pan=normalized((note.pan+1)*.5)*2-1;break;
    case PianoNoteProperty::Pitch:
        if(note.pitchCurve.empty())note.pitchCurve.push_back({{},0.});
        for(auto &point:note.pitchCurve)point.cents=(normalized(.5+point.cents/2400.)-.5)*2400.;
        break;
    case PianoNoteProperty::Volume:expression(note.volumeCurve,1.);break;
    case PianoNoteProperty::Pressure:expression(note.pressureCurve,0.);break;
    case PianoNoteProperty::Brightness:expression(note.brightnessCurve,64./127.);break;
    }
}
} // namespace

std::unordered_set<std::string> pianoToolTargets(const Pattern &pattern,
    const std::unordered_set<std::string> &selection,std::string_view channel) {
    std::unordered_set<std::string> ids;
    for(const auto &note:pattern.notes)
        if(note.channelId==channel && selection.contains(note.id))ids.insert(note.id);
    if(ids.empty())
        for(const auto &note:pattern.notes)if(note.channelId==channel)ids.insert(note.id);
    return ids;
}

void applyPianoNoteTool(Pattern &pattern,const Document &document,std::string_view channel,
    const std::unordered_set<std::string> &ids,PianoNoteTool tool,const PianoNoteToolSettings &s,
    std::span<const Marker> pitchMarkers,std::span<const Marker> meterMarkers) {
    const auto reference=document.referenceHz;
    const auto hz=[&](const Note &note){return note.pitch.hz(reference);};
    const auto step=std::clamp(s.step,1./128.,16.);
    const auto gate=std::clamp(s.gate/100.,.01,2.);
    const auto noteGrid=[&](double at) {
        auto *grid=patternTuningGrid(document,pattern);
        const auto marker=std::upper_bound(pitchMarkers.begin(),pitchMarkers.end(),at+1e-8,
            [](double beat,const Marker &mark){return beat<mark.at.value();});
        if(marker!=pitchMarkers.begin() && std::prev(marker)->scaleGrid)grid=&*std::prev(marker)->scaleGrid;
        return grid;
    };
    // Very short equaves can fit millions of degrees into the selection.
    // The roll thins its display grid. Edit the full set by row index.
    std::map<const PatternPitchGrid *,TuningSnapGrid> customGrids;
    const auto customGrid=[&](const PatternPitchGrid *grid)->const TuningSnapGrid * {
        if ((grid?grid->scale:document.tuning).equalPeriod.empty())return nullptr;
        return &customGrids.try_emplace(grid,document,grid).first->second;
    };
    std::mt19937 random(unsigned(std::max(0,s.seed)));
    std::uniform_real_distribution<double> unit(0.,1.);
    const auto signedRandom=[&]{return unit(random)*2.-1.;};
    std::vector<std::size_t> selected;
    for(std::size_t i=0;i<pattern.notes.size();++i)
        if(pattern.notes[i].channelId==channel && ids.contains(pattern.notes[i].id))selected.push_back(i);
    if(selected.empty() && !(tool==PianoNoteTool::Random && s.generate))return;
    const auto &notes=pattern.notes;
    std::optional<FjsIndex> names;
    if((tool==PianoNoteTool::Glue || tool==PianoNoteTool::Chop || tool==PianoNoteTool::Claw ||
        tool==PianoNoteTool::Arpeggiate || tool==PianoNoteTool::Flam) &&
       std::ranges::any_of(notes,[](const Note &n){return bool(n.fjsOrigin);}))
        names.emplace(pattern);
    std::ranges::sort(selected,[&](std::size_t a,std::size_t b){
        return std::tuple{notes[a].start.value(),hz(notes[a]),a}<std::tuple{notes[b].start.value(),hz(notes[b]),b};
    });
    std::vector<std::pair<std::size_t,std::size_t>> chords;
    for(std::size_t first=0;first<selected.size();){
        auto last=first+1;
        while(last<selected.size() && notes[selected[first]].start==notes[selected[last]].start)++last;
        chords.emplace_back(first,last);
        first=last;
    }
    std::vector<Note> added;
    const auto add=[&](Note note){
        if(added.size()>=maxGenerated)throw std::runtime_error("This tool would generate too many notes.");
        added.push_back(std::move(note));
    };
    std::unordered_map<std::string,std::string> redirect;
    const auto after=[&](std::size_t index)->Note&{return pattern.notes[index];};
    const double first=selected.empty()?0.:notes[selected.front()].start.value();
    double last=first,low=std::numeric_limits<double>::infinity(),high=0.;
    for(auto index:selected){
        last=std::max(last,endOf(notes[index]));
        low=std::min(low,hz(notes[index]));
        high=std::max(high,hz(notes[index]));
    }
    const auto adjust=[&](Note &note){
        note.velocity=std::clamp(note.velocity*s.velocity/100.,0.,1.);
        note.pan=std::clamp(note.pan+s.pan/100.,-1.,1.);
        const auto levels=[&](PianoNoteProperty property,double offset){
            if(offset)transformLevels(note,property,[&](double value){return value+offset/100.;});
        };
        levels(PianoNoteProperty::Volume,s.volume);
        levels(PianoNoteProperty::Pressure,s.pressure);
        levels(PianoNoteProperty::Brightness,s.brightness);
        if(s.pitch)retune(note,hz(note)*std::exp2(s.pitch/1200.),reference);
    };

    switch(tool){
    case PianoNoteTool::Legato:
    case PianoNoteTool::Articulate:
    case PianoNoteTool::Strum:
        for(std::size_t group=0;group<chords.size();++group){
            const auto [begin,end]=chords[group];
            const auto onset=notes[selected[begin]].start.value();
            const auto next=group+1<chords.size()?notes[selected[chords[group+1].first]].start.value():last;
            for(auto position=begin;position<end;++position){
                auto &note=after(selected[position]);
                if(tool==PianoNoteTool::Legato){
                    if(group+1<chords.size())resize(note,next-onset);
                }else if(tool==PianoNoteTool::Articulate){
                    const auto base=s.useNoteLength?note.duration.value():next-onset;
                    resize(note,base*(gate+signedRandom()*s.variation/100.)-s.spacing);
                }else{
                    const bool reverse=(s.order==1)!=(s.alternate && group%2!=0);
                    const auto rank=double(reverse?end-position-1:position-begin);
                    const auto oldEnd=endOf(note);
                    note.start=Beat::fromDouble(std::max(0.,onset+rank*s.spacing));
                    if(s.keepEnd)resize(note,oldEnd-note.start.value());
                    note.velocity=std::clamp(note.velocity+s.variation*rank/100./double(end-begin),0.,1.);
                }
            }
        }
        break;
    case PianoNoteTool::Chop:
    case PianoNoteTool::Claw:
        for(auto index:selected){
            Note tail=notes[index];
            Note *piece=&after(index);
            const auto origin=tail.start.value();
            const auto finish=endOf(tail);
            if(tail.duration.value()<=step+minLength && tool==PianoNoteTool::Chop)continue;
            for(unsigned i=0;;++i){
                const auto boundary=origin+(i+1)*step;
                if(boundary<finish-minLength){
                    auto [head,remainder]=splitRollNote(tail,boundary,reference);
                    if(names && !i)remainder.fjsOrigin=names->detached(tail);
                    tail=std::move(remainder);
                    if(piece)*piece=std::move(head);else add(std::move(head));
                }else{
                    if(piece)*piece=std::move(tail);else add(std::move(tail));
                }
                auto &fragment=piece?*piece:added.back();
                if(tool==PianoNoteTool::Claw){
                    const auto removed=fragment.duration.value()*(1.-std::min(1.,gate));
                    fragment.start=Beat::fromDouble(std::max(0.,fragment.start.value()-double(i)*step*s.spacing));
                    if(removed>0)resize(fragment,fragment.duration.value()-removed);
                }else{
                    resize(fragment,std::min(fragment.duration.value(),step*gate));
                    adjust(fragment);
                }
                if(boundary>=finish-minLength)break;
                piece=nullptr;
            }
        }
        break;
    case PianoNoteTool::Glue:{
        std::map<std::tuple<double,unsigned,double,double,bool>,std::size_t> prior;
        // Equal pitches can have distinct incoming identities or anchor
        // different groups. Merging such attacks loses the next retuning.
        std::unordered_set<std::string_view> mapped;
        for(const auto &n:notes)for(const auto &link:n.pitchLinks)if(link.nominal) {
            mapped.insert(link.source);
            mapped.insert(n.id);
        }
        for(auto index:selected){
            const auto &note=notes[index];
            // Expression and linked notes have meaningful attack/release edges.
            if(note.slide || note.glideCents || !note.pitchCurve.empty() || !note.volumeCurve.empty() ||
               !note.pressureCurve.empty() || !note.brightnessCurve.empty() || note.midiKeyRelease ||
               note.sampleOffsetSeconds || (names && !names->find(note.id)->origin.empty()) || mapped.contains(note.id))continue;
            const auto key=std::tuple{hz(note),note.midiChannel,note.velocity,note.pan,note.muted};
            const auto [it,inserted]=prior.try_emplace(key,index);
            if(inserted)continue;
            auto &previous=after(it->second);
            if(note.start.value()>endOf(previous)+minLength){it->second=index;continue;}
            resize(previous,std::max(endOf(previous),endOf(note))-previous.start.value());
            redirect.emplace(note.id,previous.id);
        }
        break;
    }
    case PianoNoteTool::Arpeggiate:
        for(const auto &[begin,end]:chords){
            if(end-begin==1)continue;
            const auto onset=notes[selected[begin]].start.value();
            auto finish=onset+minLength;
            for(auto position=begin;position<end;++position)finish=std::max(finish,endOf(notes[selected[position]]));
            const auto count=end-begin, pitches=count*std::size_t(std::max(1,s.octaves));
            for(std::size_t tick=0;onset+double(tick)*step<finish-minLength;++tick){
                const auto at=onset+double(tick)*step;
                auto pick=tick%pitches;
                if(s.order==1)pick=pitches-1-pick;
                if(s.order==2 && pitches>1){
                    const auto bounce=tick%(2*pitches-2);
                    pick=std::min(bounce,2*pitches-2-bounce);
                }
                if(s.order==3)pick=std::uniform_int_distribution<std::size_t>(0,pitches-1)(random);
                auto note=notes[selected[begin+pick%count]];
                if(names)note.fjsOrigin=names->detached(note,int(pick/count));
                newAttack(note);
                note.start=Beat::fromDouble(at);
                resize(note,std::min(finish-at,step*gate));
                retune(note,hz(note)*std::exp2(double(pick/count)),reference);
                adjust(note);
                add(std::move(note));
            }
            for(auto position=begin;position<end;++position)redirect.emplace(notes[selected[position]].id,"");
        }
        break;
    case PianoNoteTool::Flam:
        for(auto index:selected){
            auto grace=notes[index];
            if(names)grace.fjsOrigin=names->detached(grace);
            newAttack(grace);
            const auto onset=grace.start.value();
            const auto delay=std::clamp(s.spacing,minLength,step);
            if(onset>=delay)grace.start=Beat::fromDouble(onset-delay);
            else after(index).start=Beat::fromDouble(onset+delay);
            resize(grace,std::min(delay,grace.duration.value()));
            adjust(grace);
            add(std::move(grace));
        }
        break;
    case PianoNoteTool::Limit:{
        const auto lower=reference*std::exp2(std::min(s.lowest,s.highest)/1200.);
        const auto upper=reference*std::exp2(std::max(s.lowest,s.highest)/1200.);
        std::map<const PatternPitchGrid *,std::vector<double>> grids;
        const auto ratio=std::exp2((s.transpose*100.+s.fine)/1200.);
        for(auto index:selected){
            auto &note=after(index);
            auto target=std::clamp(hz(note)*ratio,lower,upper);
            if(s.snap){
                const auto grid=noteGrid(note.start.value());
                if(const auto *rows=customGrid(grid)){
                    auto row=rows->rowIndex(target);
                    const auto nearest=rows->rowFrequency(row);
                    if(s.snap==2 && nearest<target*(1.-1e-12))++row;
                    if(s.snap==3 && nearest>target*(1.+1e-12))--row;
                    retune(note,rows->rowFrequency(row),reference);
                    continue;
                }
                const auto [it,inserted]=grids.try_emplace(grid);
                if(inserted)it->second=tuningGrid(document,lower,upper,grid);
                const auto &pitches=it->second;
                if(!pitches.empty()){
                    const auto upperPitch=std::lower_bound(pitches.begin(),pitches.end(),target);
                    if(upperPitch==pitches.end())target=pitches.back();
                    else if(upperPitch==pitches.begin() || s.snap==2)target=*upperPitch;
                    else{
                        const auto below=*std::prev(upperPitch);
                        target=*upperPitch==target?target:
                            s.snap==3 || target/below<=*upperPitch/target?below:*upperPitch;
                    }
                }
            }
            retune(note,target,reference);
        }
        break;
    }
    case PianoNoteTool::Flip:
        {
        std::unordered_map<std::string,NoteSlide> reversed;
        const auto lastStart=notes[selected.back()].start.value();
        for(auto index:selected){
            auto &note=after(index);
            if(s.horizontal){
                const auto mirrored=s.keepStarts?first+lastStart-note.start.value():first+last-endOf(note);
                note.start=Beat::fromDouble(std::max(0.,mirrored));
                if(note.slide && ids.contains(note.slide->target)){
                    auto shape=note.slide->shape;
                    switch(shape){
                    case AutomationShape::EaseIn:shape=AutomationShape::EaseOut;break;
                    case AutomationShape::EaseOut:shape=AutomationShape::EaseIn;break;
                    case AutomationShape::EaseInStrong:shape=AutomationShape::EaseOutStrong;break;
                    case AutomationShape::EaseOutStrong:shape=AutomationShape::EaseInStrong;break;
                    default:break;
                    }
                    reversed.insert_or_assign(note.slide->target,NoteSlide{note.id,shape});
                    note.slide.reset();
                }
            }
            if(s.vertical)retune(note,low*(high/hz(note)),reference);
        }
        for(auto index:selected)if(const auto it=reversed.find(notes[index].id);it!=reversed.end())
            after(index).slide=it->second;
        break;
        }
    case PianoNoteTool::Random:{
        const auto lowest=reference*std::exp2(std::min(s.lowest,s.highest)/1200.);
        const auto highest=reference*std::exp2(std::max(s.lowest,s.highest)/1200.);
        std::map<const PatternPitchGrid *,std::vector<double>> grids;
        const auto randomPitch=[&](double at){
            if(s.quantizePitch){
                const auto grid=noteGrid(at);
                if(const auto *rows=customGrid(grid)){
                    int firstRow=rows->rowIndex(lowest),lastRow=rows->rowIndex(highest);
                    if(rows->rowFrequency(firstRow)<lowest*(1.-1e-12))++firstRow;
                    if(rows->rowFrequency(lastRow)>highest*(1.+1e-12))--lastRow;
                    if(firstRow>lastRow)throw std::runtime_error("The selected range contains no pitches in the active tuning.");
                    return rows->rowFrequency(std::uniform_int_distribution<int>(firstRow,lastRow)(random));
                }
                const auto [it,inserted]=grids.try_emplace(grid);
                if(inserted)it->second=tuningGrid(document,lowest,highest,grid);
                const auto &pitches=it->second;
                if(!pitches.empty())return pitches[std::uniform_int_distribution<std::size_t>(0,pitches.size()-1)(random)];
                throw std::runtime_error("The selected range contains no pitches in the active tuning.");
            }
            return lowest*std::pow(highest/lowest,unit(random));
        };
        if(s.generate){
            if(selected.empty())for(int bar=0;bar<std::max(1,s.bars);++bar){
                const auto meter=meterAt(meterMarkers,last+1e-8);
                last+=meter.numerator*4./meter.denominator;
            }
            if((last-first)/step>maxGenerated)throw std::runtime_error("This tool would generate too many notes.");
            for(std::uint64_t tick=0;first+double(tick)*step<last-minLength;++tick){
                const auto at=first+double(tick)*step;
                if(tick && unit(random)>s.amount/100.)continue;
                std::set<double> pitches;
                for(int voice=0;voice<std::max(1,s.polyphony);++voice){
                    const auto pitch=randomPitch(at);
                    if(!pitches.insert(pitch).second)continue;
                    const auto duration=std::min(last-at,step*std::max(.01,gate+signedRandom()*s.variation/100.));
                    Note note{newId(),Beat::fromDouble(at),Beat::fromDouble(duration),
                              Pitch::relative(hzToCents(pitch,reference)),.75,std::string(channel)};
                    adjust(note);
                    if(s.merge && !added.empty() && added.back().pitch==note.pitch &&
                       std::abs(endOf(added.back())-at)<minLength)
                        resize(added.back(),endOf(note)-added.back().start.value());
                    else add(std::move(note));
                }
            }
        }else for(auto index:selected){
            auto &note=after(index);
            const auto perturb=[&](PianoNoteProperty property,double amount){
                if(amount)transformLevels(note,property,[&](double value){return value+signedRandom()*amount/100.;});
            };
            perturb(PianoNoteProperty::Velocity,s.variation);
            perturb(PianoNoteProperty::Pan,s.pan);
            perturb(PianoNoteProperty::Volume,s.volume);
            perturb(PianoNoteProperty::Pressure,s.pressure);
            perturb(PianoNoteProperty::Brightness,s.brightness);
            if(s.pitch)retune(note,hz(note)*std::exp2(signedRandom()*s.pitch/1200.),reference);
        }
        break;
    }
    case PianoNoteTool::Levels:
    case PianoNoteTool::Lfo:
        for(auto index:selected){
            auto &note=after(index);
            const auto lfo=[&](double elapsed){
                const auto time=note.start.value()-first+elapsed;
                const auto fraction=std::clamp(time/std::max(minLength,last-first),0.,1.);
                const auto phase=s.phase/360.+time*(s.rate+(s.sweep?(s.endRate-s.rate)*fraction*.5:0.));
                const auto amount=s.sweep?std::lerp(s.amount,s.endAmount,fraction):s.amount;
                return std::clamp(s.center/100.+cycle(phase,s.waveform)*amount/100.,0.,1.);
            };
            if(tool==PianoNoteTool::Lfo && s.property!=PianoNoteProperty::Velocity && s.property!=PianoNoteProperty::Pan){
                const auto length=note.duration.value();
                const auto resolution=std::max({1.,s.rate,s.sweep?s.endRate:0.})*24.;
                const auto samples=int(std::clamp(std::ceil(length*resolution),1.,1024.));
                const auto fill=[&](auto &curve,const auto &value){
                    curve.clear();
                    curve.reserve(samples+1);
                    for(int i=0;i<=samples;++i){
                        const auto at=Beat::fromDouble(length*i/samples);
                        if(!curve.empty() && at.value()<=curve.back().at.value())continue;
                        curve.push_back({at,value(lfo(at.value())),s.waveform==2});
                    }
                };
                const auto identity=[](double value){return value;};
                switch(s.property){
                case PianoNoteProperty::Pitch:fill(note.pitchCurve,[](double value){return (value-.5)*2400.;});break;
                case PianoNoteProperty::Volume:fill(note.volumeCurve,identity);break;
                case PianoNoteProperty::Pressure:fill(note.pressureCurve,identity);break;
                case PianoNoteProperty::Brightness:fill(note.brightnessCurve,identity);break;
                default:break;
                }
                continue;
            }
            transformLevels(note,s.property,[&](double value){
                if(tool==PianoNoteTool::Lfo)return lfo(0.);
                const auto delta=(value-s.center/100.)*s.gain/100.;
                return s.center/100.+std::copysign(std::pow(std::abs(delta),std::exp2(s.tension)),delta)+s.offset/100.;
            });
        }
        break;
    }
    if(!redirect.empty()){
        std::erase_if(pattern.notes,[&](const Note &note){return redirect.contains(note.id);});
        for(auto &note:pattern.notes)if(note.slide){
            if(const auto link=redirect.find(note.slide->target);link!=redirect.end())note.slide->target=link->second;
            if(note.slide->target==note.id)note.slide.reset();
        }
    }
    pattern.notes.insert(pattern.notes.end(),std::make_move_iterator(added.begin()),std::make_move_iterator(added.end()));
}
} // namespace cw
