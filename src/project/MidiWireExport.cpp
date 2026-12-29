// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/MidiWireExport.h"
#include "project/MidiTuningPlan.h"
#include "project/Export.h"
#include "project/MidiExportProgram.h"
#include "project/MidiReleaseMessages.h"
#include "engine/CompiledPluginSysEx.h"
#include "engine/PluginControlHistory.h"
#include "engine/MidiPlayback.h"
#include <algorithm>
#include <map>
#include <set>
#include <tuple>
namespace cw {
namespace {
using Bytes=std::vector<unsigned char>;
using Scope=std::pair<std::size_t,std::uint64_t>;
void vlq(Bytes &b,std::uint32_t value){
    if(value>0x0fffffff)throw std::runtime_error("MIDI delta exceeds standard range");
    unsigned char tmp[4];unsigned n=0;tmp[n++]=value&127;while((value>>=7))tmp[n++]=(value&127)|128;while(n)b.push_back(tmp[--n]);
}
struct Lane {
    unsigned sustain=0,sostenuto=0,pressure=0,brightness=64,memberPressure=0,memberBrightness=64;
    int masterPressure=-1,masterBrightness=-1;
    unsigned rpnMsb=127,rpnLsb=127,nrpnMsb=127,nrpnLsb=127,dataMsb=0,dataLsb=0;bool nrpn=false;

    int range=2,bend=8192;
    bool bendKnown=false;
};
struct SourcePrefix {
    bool opaqueSysEx=false;
    std::array<std::optional<PluginSourceControlHistory::ProgramPosition>,16> lastProgram{};
    bool needsPreRoll(const PlaybackEvent &e)const noexcept{
        const auto &program=lastProgram[e.midi.channel];
        const bool programBeforeOnset=!program || (e.playback.valid &&
            (program->at.value()<e.playback.sourceBeat || (program->at.value()==e.playback.sourceBeat &&
              program->order && e.captureOrder && program->order<e.captureOrder)));
        return e.elapsedSeconds>0 && (opaqueSysEx || !programBeforeOnset);
    }
};
struct Port {Bytes bytes;std::uint32_t prior=0;bool begun=false;std::array<Lane,16> lanes;SourcePrefix prefix;const Clip *clip=nullptr;unsigned cycle=0;};
struct Voice {std::size_t port=0;unsigned channel=0,key=0;int bend=8192;bool down=true,latched=false;unsigned pressure=0,brightness=64,memberPressure=0,memberBrightness=64;double base=0;};
struct Profile {double low=0,high=0;unsigned key=0;double base=0;};
double pitch(double hz){if(!std::isfinite(hz) || hz<=0)throw std::runtime_error("Invalid MIDI export frequency");return 69+12*std::log2(hz/440);}
}
std::vector<Bytes> compileMidiWireTracks(const Document &d,const RenderPlan &p,MidiExportReport &report,
    const std::atomic<bool> *cancel,std::set<std::string> *requiredPreRoll,std::atomic<float> *progress){
    return compileMidiWireTracks(d,p,report,cancel,requiredPreRoll,progress,{});
}
std::vector<Bytes> compileMidiWireTracks(const Document &d,const RenderPlan &p,MidiExportReport &report,
    const std::atomic<bool> *cancel,std::set<std::string> *requiredPreRoll,std::atomic<float> *progress,MidiBendRange bendRange,MidiTuningPlan *tunings){
    bendRange.validate();
    if(auto projected=projectClipPlayback(d))return compileMidiWireTracks(*projected,p,report,cancel,requiredPreRoll,progress,bendRange,tunings);
    if(!p.pluginSysEx || !p.pluginSysEx->wireExport || !p.pluginSysEx->document || *p.pluginSysEx->document!=d)
        throw std::runtime_error("MIDI source export plan mismatch");
    auto check=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");};check();
    validate(d);
    if(!std::isfinite(p.pluginSysEx->wireSampleRate) || p.pluginSysEx->wireSampleRate<8000 || p.pluginSysEx->wireSampleRate>384000)throw std::runtime_error("Invalid MIDI source export sample rate");
    auto tick=[&](std::uint64_t frame){const auto beat=p.tempo.beatAt(double(frame)/p.pluginSysEx->wireSampleRate);
        if(!std::isfinite(beat) || beat<0 || beat>double(UINT32_MAX)/960)throw std::runtime_error("MIDI timeline exceeds tick capacity");
        return std::uint32_t(std::llround(beat*960));};
    std::map<std::uint64_t,std::pair<const Clip *,unsigned>> origins;
    for(const auto &clip:d.clips){check();const auto count=clipCycleCount(clip);
        for(unsigned cycle=0;cycle<count;++cycle){check();if(origins.size()>=65536)throw std::runtime_error("MIDI source contexts exceed export capacity");
            if(!origins.emplace(midiClipContext(clip.id,cycle),std::pair{&clip,cycle}).second)throw std::runtime_error("MIDI Clip context identity collision");}}
    std::map<Scope,std::size_t> destinations;std::vector<Port> ports;
    for(const auto &e:p.midiEvents)if(e.kind==1){check();const Scope scope{e.channel,e.address.context};if(destinations.contains(scope))continue;
        if(ports.size()>=256)throw std::runtime_error("Source-preserving MIDI export exceeds 256 isolated ports");
        const auto origin=origins.find(e.address.context);if(origin==origins.end())throw std::runtime_error("MIDI source Clip context missing");
        const auto index=ports.size();destinations.emplace(scope,index);ports.emplace_back();auto &port=ports.back();port.clip=origin->second.first;port.cycle=origin->second.second;
        const auto &name=d.channels[e.channel].name;
        port.bytes.insert(port.bytes.end(),{0,0xff,0x03});vlq(port.bytes,std::uint32_t(name.size()));port.bytes.insert(port.bytes.end(),name.begin(),name.end());
        port.bytes.insert(port.bytes.end(),{0,0xff,0x21,1,static_cast<unsigned char>(index)});
    }
    const auto readHistory=[&](const Port &port,std::size_t channel){
        return compileMidiSourceControlHistory(d,port.clip->id,port.cycle,d.channels[channel].id,{port.clip->sourceOffset,false,{}});
    };
    const auto recordPreRoll=[&](const Port &port,const SourcePrefix &prefix,const PlaybackEvent &e){
        const auto pattern=std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &item){return item.id==port.clip->patternId;});
        report.preRoll=MidiExportPreRoll{port.clip->id,pattern==d.patterns.end()?port.clip->patternId:pattern->name,
            d.channels[e.channel].name,e.playback.sourceBeat,p.tempo.beatAt(double(e.frame)/p.pluginSysEx->wireSampleRate),
            e.midi.channel,port.cycle,prefix.opaqueSysEx};
    };
    if(requiredPreRoll){
        std::vector<std::optional<SourcePrefix>> prefixes(ports.size());
        for(const auto &e:p.events){
            check();
            if(!e.on || e.pitch || e.expression || e.velocity<=0 || e.elapsedSeconds<=0)continue;
            const auto index=destinations.at({e.channel,e.midi.context});
            const auto &port=ports[index];
            if(requiredPreRoll->contains(port.clip->id))continue;
            auto &prefix=prefixes[index];
            if(!prefix){
                auto history=readHistory(port,e.channel);
                prefix=SourcePrefix{std::any_of(history.preset.controls.begin(),history.preset.controls.end(),
                    [](const auto &event){return std::holds_alternative<PluginPresetSysEx>(event);}),history.lastProgram};
            }
            if(prefix->needsPreRoll(e)){
                if(requiredPreRoll->empty())recordPreRoll(port,*prefix,e);
                requiredPreRoll->insert(port.clip->id);
            }
        }
        if(!requiredPreRoll->empty())return {};
    }
    if(bendRange.fixedSemitones)
        for(auto &port:ports)for(auto &lane:port.lanes)lane.range=bendRange.fixedSemitones;
    std::map<std::uint64_t,Profile> profiles;
    for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression && e.velocity>0){check();const auto v=pitch(e.hz);profiles.emplace(e.id,Profile{v,v});}
    for(const auto &e:p.events)if(e.pitch){check();if(auto i=profiles.find(e.id);i!=profiles.end()){const auto v=pitch(e.hz);i->second.low=std::min(i->second.low,v);i->second.high=std::max(i->second.high,v);}}
    for(auto &[id,profile]:profiles){
        const auto key=MidiTuningPlan::resolve(tunings,id,profile.low,profile.high);
        profile.key=unsigned(key.number);
        profile.base=key.base;
    }
    for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression && e.velocity>0){
        const auto &profile=profiles.at(e.id);
        auto &lane=ports.at(destinations.at({e.channel,e.midi.context})).lanes.at(e.midi.channel);
        lane.range=std::max(lane.range,bendRange.forTrajectory(profile.base,profile.low,profile.high));
    }
    std::uint32_t time=0;std::size_t writes=0,encodedBytes=0;
    constexpr std::size_t maxWireBytes=128*1024*1024;
    for(const auto &port:ports)encodedBytes+=port.bytes.size();
    auto write=[&](std::size_t port,std::span<const unsigned char> bytes){check();if(++writes>8000000)throw std::runtime_error("MIDI source expansion exceeds export capacity");
        if(encodedBytes>maxWireBytes || bytes.size()>maxWireBytes-encodedBytes || maxWireBytes-encodedBytes-bytes.size()<9)throw std::runtime_error("MIDI source byte expansion exceeds export capacity");
        encodedBytes+=bytes.size()+9;
        auto &out=ports.at(port);if(time<out.prior)throw std::runtime_error("MIDI event time moved backwards");
        vlq(out.bytes,time-out.prior);
        if(!bytes.empty() && bytes.front()==0xf0){if(bytes.size()<2 || bytes.back()!=0xf7)throw std::runtime_error("Incomplete SysEx export message");
            out.bytes.push_back(0xf0);vlq(out.bytes,std::uint32_t(bytes.size()-1));out.bytes.insert(out.bytes.end(),bytes.begin()+1,bytes.end());}
        else out.bytes.insert(out.bytes.end(),bytes.begin(),bytes.end());out.prior=time;
    };
    auto msg=[&](std::size_t port,std::initializer_list<unsigned char> bytes){write(port,bytes);};
    auto cc=[&](std::size_t port,unsigned channel,unsigned controller,unsigned value){msg(port,{static_cast<unsigned char>(0xb0|channel),static_cast<unsigned char>(controller),static_cast<unsigned char>(value)});};
    auto negotiate=[&](std::size_t port,unsigned channel){const auto &l=ports[port].lanes[channel];
        for(auto pair:{std::pair{101u,0u},std::pair{100u,0u},std::pair{6u,unsigned(l.range)},std::pair{38u,0u},std::pair{101u,127u},std::pair{100u,127u},std::pair{6u,l.dataMsb},std::pair{38u,l.dataLsb}})cc(port,channel,pair.first,pair.second);
        cc(port,channel,l.nrpn?99:101,l.nrpn?l.nrpnMsb:l.rpnMsb);cc(port,channel,l.nrpn?98:100,l.nrpn?l.nrpnLsb:l.rpnLsb);
    };
    std::map<std::uint64_t,Voice> voices;
    struct LatchChase {unsigned remaining=0;bool armed=false;std::vector<std::uint64_t> releases;};
    std::map<std::pair<std::size_t,unsigned>,LatchChase> latchChases;
    for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression && e.velocity>0 && e.midiSostenuto)
        ++latchChases[{destinations.at({e.channel,e.midi.context}),e.midi.channel}].remaining;
    std::map<std::uint64_t,double> sameFramePitch;
    std::map<std::pair<std::uint64_t,unsigned>,unsigned> sameFrameExpression;
    const auto releaseMessages=midiReleaseMessages(d,cancel);
    auto off=[&](Voice &v,const PlaybackEvent *event=nullptr){if(v.down){
        const auto release=midiReleaseMessage(releaseMessages,event);
        msg(v.port,{static_cast<unsigned char>((release.zeroVelocityNoteOn?0x90:0x80)|v.channel),static_cast<unsigned char>(v.key),static_cast<unsigned char>(release.velocity)});v.down=false;
    }};
    auto byte=[](double value){return unsigned(std::clamp(int(std::lround(value*127)),0,127));};
    auto combined=[](unsigned member,int master,unsigned kind){return master<0?member:kind==1?std::max(member,unsigned(master)):unsigned(std::clamp(int(member)+master-64,0,127));};
    auto writeExpression=[&](std::size_t port,unsigned channel,unsigned kind,unsigned value){
        auto &lane=ports[port].lanes[channel];
        if(kind==1){lane.pressure=value;msg(port,{static_cast<unsigned char>(0xd0|channel),static_cast<unsigned char>(value)});}
        else {lane.brightness=value;cc(port,channel,74,value);}
    };
    auto expression=[&](Voice &v,unsigned kind,unsigned member){auto &lane=ports[v.port].lanes[v.channel];
        const auto master=kind==1?lane.masterPressure:lane.masterBrightness;
        const auto value=combined(member,master,kind);
        for(const auto &[id,other]:voices){const auto change=sameFrameExpression.find({id,kind});
            const auto raw=change==sameFrameExpression.end()?(kind==1?other.memberPressure:other.memberBrightness):change->second;
            if(&other!=&v && other.port==v.port && other.channel==v.channel && combined(raw,master,kind)!=value)
                throw std::runtime_error("Source-preserving MIDI export needs compatible expression on overlapping notes of one source channel (tick "+std::to_string(time)+", channel "+std::to_string(v.channel+1)+", kind "+std::to_string(kind)+", member update)");}
        if(kind==1){v.memberPressure=member;v.pressure=value;lane.memberPressure=member;}
        else {v.memberBrightness=member;v.brightness=value;lane.memberBrightness=member;}
        writeExpression(v.port,v.channel,kind,value);
    };
    auto refreshExpression=[&](std::size_t port,unsigned channel,unsigned kind){auto &lane=ports[port].lanes[channel];
        const auto master=kind==1?lane.masterPressure:lane.masterBrightness;
        unsigned value=combined(kind==1?lane.memberPressure:lane.memberBrightness,master,kind);bool found=false;
        for(auto &[id,voice]:voices){if(voice.port!=port || voice.channel!=channel)continue;
            const auto change=sameFrameExpression.find({id,kind});
            const auto raw=change==sameFrameExpression.end()?(kind==1?voice.memberPressure:voice.memberBrightness):change->second;
            const auto next=combined(raw,master,kind);
            if(found && next!=value)throw std::runtime_error("Source-preserving MIDI export needs compatible expression on overlapping notes of one source channel (tick "+std::to_string(time)+", channel "+std::to_string(channel+1)+", kind "+std::to_string(kind)+", manager update)");
            found=true;value=next;
            (kind==1?voice.pressure:voice.brightness)=next;
        }
        writeExpression(port,channel,kind,value);
    };
    const auto writeBend=[&](std::size_t port,unsigned channel){
        auto &lane=ports[port].lanes[channel];
        msg(port,{static_cast<unsigned char>(0xe0|channel),static_cast<unsigned char>(lane.bend&127),static_cast<unsigned char>(lane.bend>>7)});
        lane.bendKnown=true;
    };
    const auto restoreActiveBend=[&](std::size_t port,unsigned channel){
        // A reset, program change or recorded sensitivity change can invalidate
        // the negotiated range during a held note, including a pedal tail.
        for(const auto &[id,voice]:voices)if(voice.port==port && voice.channel==channel){
            (void)id;
            negotiate(port,channel);
            writeBend(port,channel);
            break;
        }
    };
    auto command=[&](std::size_t port,unsigned channel,unsigned controller,unsigned value,MidiControlKind kind){
        auto &l=ports[port].lanes.at(channel);
        if(kind==MidiControlKind::ProgramChange){msg(port,{static_cast<unsigned char>(0xc0|channel),static_cast<unsigned char>(controller)});restoreActiveBend(port,channel);return;}
        // Preserve original source channels even for device/global channel modes.
        const bool latch=controller==66 && l.sostenuto<64 && value>=64;
        cc(port,channel,controller,controller==74?combined(value,l.masterBrightness,2):value);
        if(controller==64)l.sustain=value;if(controller==66)l.sostenuto=value;if(controller==74){l.memberBrightness=value;l.brightness=combined(value,l.masterBrightness,2);}
        if(controller==101){l.rpnMsb=value;l.nrpn=false;}if(controller==100){l.rpnLsb=value;l.nrpn=false;}
        if(controller==99){l.nrpnMsb=value;l.nrpn=true;}if(controller==98){l.nrpnLsb=value;l.nrpn=true;}
        if(controller==6)l.dataMsb=value;if(controller==38)l.dataLsb=value;
        if(controller==121){const auto range=l.range,priorBend=l.bend;const bool pressure=l.masterPressure>=0,brightness=l.masterBrightness>=0;l=Lane{};l.range=range;l.bend=priorBend;if(pressure)l.masterPressure=0;if(brightness)l.masterBrightness=64;}
        for(auto i=voices.begin();i!=voices.end();){auto &v=i->second;if(v.port!=port || v.channel!=channel){++i;continue;}
            if(latch)v.latched=v.down;if((controller==66 && value<64) || controller==121)v.latched=false;
            if(controller==74){v.memberBrightness=value;v.brightness=l.brightness;}
            // Channel modes 124..127 also release keys. Keep pedal-held voices
            // until their original hold condition clears; do not hard-kill them.
            if(controller==120 || controller>=123)off(v);
            if(controller==120 || (!v.down && l.sustain<64 && !(l.sostenuto>=64 && v.latched)))i=voices.erase(i);else ++i;
        }
        if(controller==121 || ((controller==6 || controller==38 || controller==96 || controller==97) &&
           !l.nrpn && l.rpnMsb==0 && l.rpnLsb==0))restoreActiveBend(port,channel);
        if(controller==121){
            if(l.masterPressure>=0)refreshExpression(port,channel,1);
            if(l.masterBrightness>=0)refreshExpression(port,channel,2);
        }
    };
    auto begin=[&](std::size_t port,std::size_t channel){auto &out=ports[port];if(out.begun)return;out.begun=true;
        const auto &instrument=d.channels.at(channel);const auto selection=initialMidiExportProgram(instrument,report.nativePresetsOmitted);
        for(unsigned lane=0;lane<16;++lane){cc(port,lane,120,0);cc(port,lane,121,0);cc(port,lane,0,selection.bank/128);cc(port,lane,32,selection.bank%128);
            msg(port,{static_cast<unsigned char>(0xc0|lane),static_cast<unsigned char>(selection.program)});negotiate(port,lane);}
        const auto history=readHistory(out,channel);
        out.prefix.lastProgram=history.lastProgram;
        for(const auto &event:history.preset.controls){check();
            if(const auto *s=std::get_if<PluginPresetSysEx>(&event)){out.prefix.opaqueSysEx=true;write(port,s->bytes);}
            else if(const auto *c=std::get_if<MidiCCMessage>(&event))command(port,c->channel,c->controller,c->value,MidiControlKind::Controller);
            else {const auto &program=std::get<MidiProgramMessage>(event);command(port,program.channel,program.program,0,MidiControlKind::ProgramChange);}
        }
        for(unsigned channel=0;channel<16;++channel)if(auto i=latchChases.find({port,channel});i!=latchChases.end() && i->second.remaining && out.lanes[channel].sostenuto>=64){
            cc(port,channel,66,0);i->second.armed=true;
        }
    };
    auto setBend=[&](Voice &v,double hz,bool onset=false){auto &lane=ports[v.port].lanes[v.channel];const auto target=pitch(hz);
        const auto value=MidiBendRange::wheel(target-v.base,lane.range);
        for(const auto &[id,other]:voices){
            if(&other==&v || other.port!=v.port || other.channel!=v.channel)continue;
            const auto change=sameFramePitch.find(id);const auto otherBend=change==sameFramePitch.end()?other.bend:MidiBendRange::wheel(pitch(change->second)-other.base,lane.range);
            if(otherBend!=value)
            throw std::runtime_error("Source-preserving MIDI export needs compatible pitch on overlapping notes of one source channel");}
        v.bend=value;
        report.maximumPitchErrorCents=std::max(report.maximumPitchErrorCents,std::abs((v.base+(double(value)-8192)*lane.range/8192-target)*100));
        if(!onset && lane.bendKnown && lane.bend==value)return;
        lane.bend=value;
        writeBend(v.port,v.channel);
    };
    report.notes=profiles.size();
    std::uint64_t preparedFrame=UINT64_MAX;
    for(std::size_t dispatch=0;dispatch<p.pluginDispatch.size();++dispatch){
        if((dispatch&1023u)==0)advanceMidiExport(progress,.45f+.43f*float(dispatch)/float(p.pluginDispatch.size()));
        const auto &ref=p.pluginDispatch[dispatch];check();time=tick(ref.frame);
        if(preparedFrame!=ref.frame){preparedFrame=ref.frame;sameFramePitch.clear();sameFrameExpression.clear();
            for(auto i=dispatch;i<p.pluginDispatch.size() && p.pluginDispatch[i].frame==ref.frame;++i){const auto &r=p.pluginDispatch[i];if(r.midi || r.sysEx)continue;const auto &e=p.events.at(r.index);
                if(e.pitch)sameFramePitch[e.id]=e.hz;
                if(e.expression)sameFrameExpression[{e.id,e.expression}]=unsigned(std::clamp(int(std::lround(e.expressionValue*127)),0,127));
            }
        }
        if(ref.sysEx){const auto &data=*p.pluginSysEx;const auto &event=data.timeline.events.at(ref.index);const auto &binding=data.bindings.at(event.context);
            const auto port=destinations.at({binding.channel,binding.context});
            begin(port,binding.channel);
            write(port,data.timeline.sources.at(event.source).bytes);
            // An opaque message may have reset any of this port's wheels.
            for(auto &lane:ports[port].lanes)lane.bendKnown=false;
            continue;
        }
        if(ref.midi){const auto &e=p.midiEvents.at(ref.index);const auto port=destinations.at({e.channel,e.address.context});begin(port,e.channel);
            if(e.kind==1 || e.kind==3)continue;
            if(e.kind==4 || e.kind==5){
                auto &lane=ports[port].lanes[e.address.channel];
                (e.kind==4?lane.masterPressure:lane.masterBrightness)=int(byte(e.masterValue));
                refreshExpression(port,e.address.channel,e.kind==4?1:2);continue;
            }
            if(e.kind==2){command(port,e.address.channel,64,0,MidiControlKind::Controller);command(port,e.address.channel,66,0,MidiControlKind::Controller);command(port,e.address.channel,123,0,MidiControlKind::Controller);continue;}
            command(port,e.address.channel,e.controller,e.value,e.messageKind);continue;
        }
        const auto &e=p.events.at(ref.index);auto found=voices.find(e.id);
        if(e.expression){if(found!=voices.end())expression(found->second,e.expression,unsigned(std::clamp(int(std::lround(e.expressionValue*127)),0,127)));continue;}
        if(e.pitch){if(found!=voices.end())setBend(found->second,e.hz);continue;}
        if(!e.on){if(found!=voices.end()){auto &v=found->second;off(v,&e);const auto &l=ports[v.port].lanes[v.channel];if(l.sustain<64 && !(l.sostenuto>=64 && v.latched))voices.erase(found);}continue;}
        if(e.velocity<=0)continue;
        const auto port=destinations.at({e.channel,e.midi.context});begin(port,e.channel);auto &lane=ports[port].lanes.at(e.midi.channel);const auto key=profiles.at(e.id).key;
        for(const auto &[id,v]:voices){(void)id;if(v.port==port && v.channel==e.midi.channel && v.key==key)throw std::runtime_error("Source-preserving MIDI export cannot independently stop overlapping copies of the same source key");}
        Voice v{port,e.midi.channel,key,lane.bend,true,false,lane.pressure,lane.brightness};
        v.base=profiles.at(e.id).base;
        if(tunings)tunings->record(e.id,time,port,e.midi.channel);
        negotiate(port,v.channel);setBend(v,e.hz,true);
        // Curves have an explicit event at the onset sample, after the On refs.
        // Seed that member component now so a second simultaneous key does not
        // temporarily use a default and falsely conflict with the first key.
        auto initialMember=[&](unsigned kind,double value,unsigned fallback){
            const auto curve=sameFrameExpression.find({e.id,kind});
            return value>=0?byte(value):curve!=sameFrameExpression.end()?curve->second:fallback;
        };
        v.memberPressure=initialMember(1,e.pressure,lane.masterPressure>=0?0:lane.memberPressure);
        v.memberBrightness=initialMember(2,e.brightness,lane.masterBrightness>=0?64:lane.memberBrightness);
        if(e.pressure>=0 || lane.masterPressure>=0)expression(v,1,v.memberPressure);
        if(e.brightness>=0 || lane.masterBrightness>=0)expression(v,2,v.memberBrightness);
        auto chase=latchChases.find({port,v.channel});
        if((e.midiSostenuto && (chase==latchChases.end() || !chase->second.armed || lane.sostenuto<64)) ||
            (!e.midiSostenuto && !e.midiReleased && chase!=latchChases.end() && chase->second.remaining))
            throw std::runtime_error("SysEx MIDI export cannot reconstruct an independently latched cropped note");
        const auto &out=ports[port];
        if(out.prefix.needsPreRoll(e)){
            recordPreRoll(out,out.prefix,e);
            throw std::runtime_error("SysEx MIDI export needs source pre-roll for cropped notes with opaque or program history");
        }
        msg(port,{static_cast<unsigned char>(0x90|v.channel),static_cast<unsigned char>(v.key),static_cast<unsigned char>(std::clamp(int(std::lround(e.velocity*127)),1,127))});
        if(!voices.emplace(e.id,v).second)throw std::runtime_error("Duplicate MIDI export voice identity");report.peakVoices=std::max(report.peakVoices,voices.size());
        if(e.midiSostenuto){
            if(!chase->second.remaining)throw std::runtime_error("Invalid MIDI latch chase count");
            if(e.midiReleased)chase->second.releases.push_back(e.id);
            if(!--chase->second.remaining){
                cc(port,v.channel,66,lane.sostenuto);
                for(auto &[id,voice]:voices){(void)id;if(voice.port==port && voice.channel==v.channel && voice.down)voice.latched=true;}
                for(auto id:chase->second.releases)off(voices.at(id));chase->second.releases.clear();
            }
        }else if(e.midiReleased){auto at=voices.find(e.id);off(at->second);if(lane.sustain<64)voices.erase(at);}
    }
    for(const auto &[key,chase]:latchChases){(void)key;if(chase.remaining)throw std::runtime_error("Incomplete MIDI latch chase");}
    if(!voices.empty())throw std::runtime_error("MIDI export contains unterminated notes");
    std::vector<Bytes> result;for(auto &port:ports){check();port.bytes.insert(port.bytes.end(),{0,0xff,0x2f,0});result.push_back(std::move(port.bytes));}
    report.ports=result.size();report.sourceChannelsPreserved=true;return result;
}
} // namespace cw
