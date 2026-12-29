// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/Export.h"
#include "core/ChannelSolo.h"
#include "core/BuiltinEffectAutomation.h"
#include "engine/AudioEngine.h"
#include "core/MidiSysExProject.h"
#include "core/ClipSourceWindow.h"
#include "project/MidiWireExport.h"
#include "project/MidiTuningPlan.h"
#include "project/MidiClipWriter.h"
#include "core/MidiTuning.h"
#include "project/MidiExportProgram.h"
#include "project/MidiInitialProjection.h"
#include "project/MidiReleaseMessages.h"
#include <algorithm>
#include <array>
#include <bit>
#include <fstream>
#include <unordered_map>
#include <map>
#include <tuple>
#include <set>
#include "core/Paths.h"
#include "platform/Process.h"
namespace cw {
using Bytes = std::vector<unsigned char>;
static void number(Bytes &b, std::uint32_t n, int size) {
    for (int i = size - 1; i >= 0; --i)
        b.push_back((n >> (i * 8)) & 255);
}
static void varlen(Bytes &b, std::uint32_t n) {
    if (n > 0x0fffffff)
        throw std::runtime_error("MIDI delta exceeds standard range");
    unsigned char tmp[4];
    int count = 0;
    tmp[count++] = n & 127;
    while ((n >>= 7))
        tmp[count++] = (n & 127) | 128;
    while (count)
        b.push_back(tmp[--count]);
}
static void commitMidiFile(const Bytes &timing,const std::vector<Bytes> &tracks,const std::filesystem::path &path,
                           const std::atomic<bool> *cancel,std::atomic<float> *progress,bool clip=false) {
    auto cancelled=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");};
    cancelled();
    auto temp=path;temp+=L".tmp";
    if(std::filesystem::exists(temp))throw std::runtime_error("Temporary MIDI output exists; choose a new filename");
    struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}} cleanup{temp};
    std::ofstream stream(temp,std::ios::binary);
    if(!stream)throw std::runtime_error("MIDI write failed");
    std::uint64_t total=14+8+timing.size(),written=0;
    for(const auto &track:tracks)total+=8+track.size();
    const auto write=[&](const Bytes &bytes) {
        constexpr std::size_t chunkSize=256*1024;
        for(std::size_t offset=0;offset<bytes.size();) {
            cancelled();
            const auto size=std::min(chunkSize,bytes.size()-offset);
            stream.write(reinterpret_cast<const char *>(bytes.data()+offset),size);
            if(!stream)throw std::runtime_error("MIDI write failed");
            offset+=size;
            written+=size;
            advanceMidiExport(progress,.92f+.07f*float(double(written)/double(total)));
        }
    };
    if(clip)write(timing);
    else {
        Bytes header{'M','T','h','d'};
        number(header,6,4);number(header,1,2);number(header,std::uint32_t(tracks.size()+1),2);number(header,960,2);
        write(header);
        const auto writeTrack=[&](const Bytes &track) {
            if(track.size()>UINT32_MAX)throw std::runtime_error("MIDI track exceeds chunk capacity");
            Bytes chunk{'M','T','r','k'};
            number(chunk,std::uint32_t(track.size()),4);
            write(chunk);
            write(track);
        };
        writeTrack(timing);
        for(const auto &track:tracks)writeTrack(track);
    }
    stream.close();
    if(!stream)throw std::runtime_error("MIDI write failed");
    cancelled();
    if(std::filesystem::exists(path))throw std::runtime_error("Output exists; choose a new filename");
    std::filesystem::rename(temp,path);
}
// Retain the legacy merge when capture provenance is incomplete, and splice the
// engine's prepared-plugin subsequences into their existing same-frame positions.
// A late Program must not change the preset of a preceding same-frame Note On.
static std::vector<RenderPlan::PluginDispatch> midiExportDispatch(const RenderPlan &plan,const std::atomic<bool> *cancel){
    auto check=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");};
    if(plan.events.size()+plan.midiEvents.size()>3000000)throw std::runtime_error("MIDI export schedule capacity exceeded");
    std::vector<RenderPlan::PluginDispatch> result;result.reserve(plan.events.size()+plan.midiEvents.size());
    std::size_t note=0,control=0;
    while(note<plan.events.size() || control<plan.midiEvents.size()){
        check();const auto nf=note<plan.events.size()?plan.events[note].frame:UINT64_MAX,cf=control<plan.midiEvents.size()?plan.midiEvents[control].frame:UINT64_MAX;
        if(cf<=nf){result.push_back({cf,control,true});++control;}else{result.push_back({nf,note});++note;}
    }
    using Scope=std::tuple<std::size_t,std::uint64_t,unsigned>;
    auto scope=[](std::size_t channel,MidiControlAddress address){return Scope{channel,address.context,address.channel};};
    std::unordered_map<std::uint64_t,Scope> noteScopes;
    for(const auto &event:plan.events)if(event.on && !event.pitch && !event.expression)
        noteScopes.emplace(event.id,scope(event.channel,event.midi));
    std::size_t ordered=0;
    for(std::size_t first=0;first<result.size();){check();auto last=first+1;while(last<result.size() && result[last].frame==result[first].frame)++last;
        if(ordered<plan.pluginDispatch.size() && plan.pluginDispatch[ordered].frame<result[first].frame)throw std::runtime_error("MIDI export dispatch reference missing");
        auto end=ordered;while(end<plan.pluginDispatch.size() && plan.pluginDispatch[end].frame==result[first].frame)++end;
        if(end!=ordered){std::set<std::pair<bool,std::size_t>> selected;
            for(auto i=ordered;i<end;++i){const auto &ref=plan.pluginDispatch[i];if(ref.sysEx || !selected.emplace(ref.midi,ref.index).second)throw std::runtime_error("Invalid MIDI export dispatch reference");}
            std::vector<std::size_t> positions;for(auto i=first;i<last;++i)if(selected.contains({result[i].midi,result[i].index}))positions.push_back(i);
            if(positions.size()!=end-ordered)throw std::runtime_error("MIDI export dispatch reference missing");
            for(std::size_t i=0;i<positions.size();++i)result[positions[i]]=plan.pluginDispatch[ordered+i];
        }
        // SMF output uses captured MIDI receipt order even when its source is
        // a mapped SDK plugin. Reorder only a complete anchored group; never
        // infer missing Note Off provenance or move context begin/end.
        if(last-first>1){
            std::map<Scope,std::vector<std::size_t>> groups;
            for(auto i=first;i<last;++i){
                const auto &ref=result[i];
                if(ref.midi){const auto &event=plan.midiEvents[ref.index];
                    if(event.kind==0)groups[scope(event.channel,event.address)].push_back(i);
                }else{const auto &event=plan.events[ref.index];const auto found=noteScopes.find(event.id);
                    if(found!=noteScopes.end())groups[found->second].push_back(i);
                }
            }
            auto expression=[&](const auto &ref){return !ref.midi && (plan.events[ref.index].pitch || plan.events[ref.index].expression);};
            auto chasedOnset=[&](const auto &ref){if(ref.midi)return false;const auto &event=plan.events[ref.index];return event.on && !event.pitch && !event.expression && event.elapsedSeconds>0;};
            auto order=[&](const auto &ref){return ref.midi?plan.midiEvents[ref.index].captureOrder:plan.events[ref.index].captureOrder;};
            auto beat=[&](const auto &ref){return ref.midi?plan.midiEvents[ref.index].sourceBeat:plan.events[ref.index].playback.sourceBeat;};
            for(const auto &[unused,positions]:groups){
                check();if(positions.size()<2)continue;
                bool valid=true,hasChase=false;std::set<std::uint64_t> orders;
                for(const auto position:positions){const auto &ref=result[position];if(chasedOnset(ref)){hasChase=true;continue;}if(expression(ref))continue;
                    const auto receipt=order(ref);const auto at=beat(ref);
                    if(!receipt || !std::isfinite(at) || at<0 || !orders.insert(receipt).second)valid=false;
                }
                if((!valid || orders.empty()) && !hasChase)continue;
                std::vector<RenderPlan::PluginDispatch> refs;refs.reserve(positions.size());
                for(const auto position:positions)refs.push_back(result[position]);
                std::stable_sort(refs.begin(),refs.end(),[&](const auto &a,const auto &b){
                    const auto ac=chasedOnset(a),bc=chasedOnset(b);if(ac!=bc)return ac;
                    if(ac || !valid || orders.empty())return false;
                    const auto x=expression(a),y=expression(b);if(x!=y)return !x;
                    if(x)return false;
                    const auto ab=beat(a),bb=beat(b);return ab<bb || (ab==bb && order(a)<order(b));
                });
                for(std::size_t i=0;i<positions.size();++i){refs[i].captureOrdered=valid && !orders.empty() && !expression(refs[i]) && !chasedOnset(refs[i]);result[positions[i]]=refs[i];}
            }
        }
        ordered=end;first=last;
    }
    if(ordered!=plan.pluginDispatch.size())throw std::runtime_error("MIDI export dispatch reference missing");
    return result;
}
static void exportMidiOnce(const Document &original,const std::filesystem::path &path,MidiExportReport *report,
    const std::atomic<bool> *cancel,std::atomic<float> *progress,MidiBendRange bendRange,
    std::set<std::string> *requiredPreRoll=nullptr,MidiTuningPlan *tunings=nullptr){
    if(report)*report={};
    advanceMidiExport(progress,.04f);
    auto cancelled=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");};
    cancelled();
    validate(original);
    const auto d=midiPhysicalControlProjection(original,cancel);
    validate(d);
    if(std::any_of(d.patterns.begin(),d.patterns.end(),[](const auto &p){return !p.pluginInputStates.empty();})){
        bool originsOmitted=false;
        const auto projected=projectInitialHistoryToMidi(d,&originsOmitted);
        exportMidiOnce(projected,path,report,cancel,progress,bendRange,requiredPreRoll,tunings);
        if(report)report->nativePresetsOmitted|=originsOmitted;
        return;
    }
    const auto hasScheduledChannelMode=[&]{
        const bool solo=std::any_of(d.channels.begin(),d.channels.end(),[](const auto &c){return c.solo;});
        for(const auto &clip:d.clips){
            cancelled();
            if(clip.muted)continue;
            const auto pattern=std::find_if(d.patterns.begin(),d.patterns.end(),
                [&](const auto &candidate){return candidate.id==clip.patternId;});
            const auto window=clipSourceWindow(clip);
            for(const auto &event:pattern->midiControls){
                if(!clip.includesChannel(event.channelId) || event.consumed || event.kind!=MidiControlKind::Controller ||
                   (event.controller!=122 && event.controller<124) ||
                   !beatDifferenceLess(beatDifference(event.at,clip.sourceOffset),window))continue;
                const auto &id=clip.channelId.empty()?event.channelId:clip.channelId;
                const auto channel=std::find_if(d.channels.begin(),d.channels.end(),
                    [&](const auto &candidate){return candidate.id==id;});
                if(!channelMutedByMix(channel->muted, channel->solo, solo))return true;
            }
        }
        return false;
    };
    const bool sourceWire=hasScheduledSysEx(d) || hasScheduledChannelMode();
    const bool clip=bendRange.format==MidiFileFormat::Pitch79;
    const bool bulk=bendRange.format==MidiFileFormat::MtsBulk;
    const bool tuningTable=bulk || bendRange.format==MidiFileFormat::Mts;
    if(sourceWire && (clip || tuningTable))
        throw std::runtime_error("Source SysEx or channel modes require MIDI 1.0 compatible export.");
    if (std::filesystem::exists(path))
        throw std::runtime_error("Output exists; choose a new filename");
    constexpr double sr = 48000;
    advanceMidiExport(progress,.12f);
    const PlaybackCancellation compileCancel{.cancelled=cancel};
    auto plan=[&] {
        try {return sourceWire?compileMidiWirePlayback(d,sr,compileCancel):compilePlayback(d,sr,compileCancel);}
        catch(const PlaybackCompileCancelled &) {throw std::runtime_error("MIDI export cancelled");}
    }();
    advanceMidiExport(progress,.28f);
    applyMidiPhysicalReleaseSchedule(plan,d,cancel);
    cancelled();
    auto checkedTick=[](double beat){
        if(!std::isfinite(beat) || beat<0 || beat>double(UINT32_MAX)/960)throw std::runtime_error("MIDI timeline exceeds tick capacity");
        return std::uint32_t(std::llround(beat*960));
    };
    auto tick = [&](std::uint64_t frame) {
        return checkedTick(plan.tempo.beatAt(double(frame) / sr));
    };
    struct Event {
        std::uint32_t tick;
        Bytes data;
    };
    std::vector<Event> meta;
    auto addTempo = [&](double beat, double bpm) {
        Bytes data{0xff, 0x51, 3};
        const auto microseconds = std::llround(60000000 / bpm);
        if(microseconds < 1 || microseconds > 0xffffff)
            throw std::runtime_error("Tempo is outside the Standard MIDI File range");
        number(data, std::uint32_t(microseconds), 3);
        meta.push_back({checkedTick(beat), std::move(data)});
    };
    addTempo(0, d.bpm);
    const auto tempoPoints = playbackTempoPoints(d);
    for(std::size_t i=0;i<tempoPoints.size();++i){
        const auto &point=tempoPoints[i];addTempo(point.at.value(),point.bpm);
        if(tempoPointShape(point)!=AutomationShape::Hold && i+1<tempoPoints.size()){
            const double end=tempoPoints[i+1].at.value();
            const auto startTick=std::uint64_t(std::llround(point.at.value()*960)),endTick=std::uint64_t(std::llround(end*960));
            if(endTick-startTick>1000000 || meta.size()+endTick-startTick>1000000)throw std::runtime_error("MIDI tempo ramp exceeds event capacity");
            // SMF has step tempo only. Per-tick integral averages preserve elapsed time at tick boundaries.
            for(auto t=startTick;t<endTick;++t){
                if((t&1023u)==0)cancelled();
                const double a=double(t)/960,b=double(t+1)/960;
                const double seconds=plan.tempo.secondsAt(b)-plan.tempo.secondsAt(a);
                addTempo(a,60*(b-a)/seconds);
            }
        }
    }
    meta.push_back({0, {0xff, 0x58, 4, 4, 2, 24, 8}});
    for (const auto &m : d.markers) {
        if (m.type != "meter" || !m.arrangementGlobal()) continue;
        const auto denominator = unsigned(m.denominator);
        const auto at = checkedTick(m.at.value());
        if (std::has_single_bit(denominator)) {
            const auto exponent = static_cast<unsigned char>(std::countr_zero(denominator));
            meta.push_back({at, {0xff, 0x58, 4, static_cast<unsigned char>(m.numerator), exponent, 24, 8}});
        } else {
            // SMF's time signature exponent cannot encode a non-power-of-two denominator.
            const auto text = "Time signature: " + std::to_string(m.numerator) + "/" + std::to_string(m.denominator);
            Bytes data{0xff, 0x06};
            varlen(data, std::uint32_t(text.size()));
            data.insert(data.end(), text.begin(), text.end());
            meta.push_back({at, std::move(data)});
        }
    }
    std::stable_sort(meta.begin(), meta.end(), [](auto &a, auto &b) { return a.tick < b.tick; });
    Bytes timing;
    std::uint32_t prior = 0;
    if(!clip)for (auto &e : meta) {
        varlen(timing, e.tick - prior);
        timing.insert(timing.end(), e.data.begin(), e.data.end());
        prior = e.tick;
    }
    timing.insert(timing.end(), {0, 0xff, 0x2f, 0});
    advanceMidiExport(progress,.36f);
    if(sourceWire){
        MidiExportReport result;std::vector<Bytes> tracks;
        try{tracks=compileMidiWireTracks(d,plan,result,cancel,requiredPreRoll,progress,bendRange,tunings);}
        catch(...){if(report)report->preRoll=std::move(result.preRoll);throw;}
        if(requiredPreRoll && !requiredPreRoll->empty()){
            if(report)report->preRoll=std::move(result.preRoll);
            return;
        }
        advanceMidiExport(progress,.92f);
        commitMidiFile(timing,tracks,path,cancel,progress);
        result.completed=true;if(report)*report=result;return;
    }
    // Match source-wire export: channel mute/solo suppresses MIDI as well as
    // audio. Keep dispatch indices intact, but do not allocate ports, negotiate
    // pitch ranges or emit controller contexts for inaudible instrument tracks.
    const bool channelSolo=std::any_of(d.channels.begin(),d.channels.end(),[](const auto &c){return c.solo;});
    auto audible=[&](std::size_t channel){const auto &c=d.channels.at(channel);return !channelMutedByMix(c.muted, c.solo, channelSolo);};
    // Look ahead over each runtime note's complete rendered pitch trajectory.
    // A fixed base key/range avoids retuning another voice or changing range mid-note.
    struct Profile {double low=0,high=0,attack=0;int key=0,range=2;double base=0;};
    std::unordered_map<std::uint64_t,Profile> profiles;
    auto midiPitch=[](double hz){if(!std::isfinite(hz) || hz<=0)throw std::runtime_error("Invalid MIDI export frequency");return 69+12*std::log2(hz/440);};
    for(const auto &e:plan.events)if(audible(e.channel) && e.on && !e.pitch && !e.expression && e.velocity>0){
        const auto value=midiPitch(e.hz);if(!profiles.emplace(e.id,Profile{value,value,value}).second)throw std::runtime_error("Duplicate MIDI export voice identity");
    }
    for(const auto &e:plan.events)if(e.pitch){auto found=profiles.find(e.id);if(found==profiles.end())continue;auto &profile=found->second;const auto value=midiPitch(e.hz);profile.low=std::min(profile.low,value);profile.high=std::max(profile.high,value);}
    for(auto &[id,p]:profiles){
        cancelled();
        const auto key=MidiTuningPlan::resolve(tunings,id,p.low,p.high);
        p.key=key.number;
        p.base=key.base;
        if(clip || tuningTable){
            if(!(p.low>=0 && p.high<128))
                throw std::runtime_error("Absolute MIDI pitch must be in the range [0, 128).");
            if(bulk && mts::pitchValue(p.low)!=mts::pitchValue(p.high))
                throw std::runtime_error("Static MTS cannot play slides. Choose real-time MTS instead.");
            p.key=std::min(127,int(std::round(p.attack)));
            if(clip){
                const auto start=*midi2::pitch79(p.attack)/512.;
                const auto span=std::max(start-p.low,p.high-start);
                if(span>127)throw std::runtime_error("MIDI 2.0 per-note bend exceeds 127 semitones.");
                p.range=std::max(2,int(std::ceil(span)));
            }
        }else p.range=bendRange.forTrajectory(p.base,p.low,p.high);
    }
    // A (port, channel) owns its rack track for the entire file. Sharing a
    // port between tracks is safe because bank, bend and CC state never cross tracks.
    using MidiLane=std::pair<std::size_t,int>;
    struct Port {std::array<std::size_t,16> rack{};std::array<bool,16> dirty{};};
    struct Track {Bytes data;std::uint32_t prior=0;};
    std::vector<Port> ports;
    std::map<std::pair<std::size_t,std::size_t>,Track> tracks;
    std::vector<std::vector<MidiLane>> freeLanes(d.channels.size());
    std::size_t freshLane=0;
    using Address=std::tuple<std::size_t,std::uint64_t,unsigned>;
    auto address=[](std::size_t channel,MidiControlAddress source){return Address{channel,source.context,source.channel};};
    struct Voice {std::size_t port;int channel,key,range;Address source{};bool down=true,sostenuto=false;double hz=440,pressure=-1,brightness=-1;int lastWheel=-1;std::uint16_t attack79=0;double base=0;};
    struct Controllers {std::size_t port;int channel;std::vector<MidiControlCommand> history;unsigned sustain=0,sostenuto=0,rpnMsb=127,rpnLsb=127,nrpnMsb=127,nrpnLsb=127,dataMsb=0,dataLsb=0;bool nrpn=false;int masterPressure=-1,masterBrightness=-1;};
    // Ordered maps make controller fan-out deterministic across builds and exports.
    std::map<std::uint64_t,Voice> voices;
    std::map<Address,Controllers> controls;
    MidiExportReport result;result.notes=profiles.size();
    std::uint32_t time=0;std::size_t controlWrites=0;
    std::map<std::size_t,mts::Table> tables;
    MidiClipWriter clipWriter;
    if(clip)clipWriter.begin();
    auto timingEvent=meta.begin();
    const auto flushTiming=[&](std::uint32_t until){
        while(timingEvent!=meta.end() && timingEvent->tick<=until){
            clipWriter.timing(timingEvent->tick,timingEvent->data);
            ++timingEvent;
        }
    };
    auto write=[&](std::size_t port,Bytes message,int tuningChannel=-1){
        if(clip){clipWriter.channel(time,port,message);return;}
        // SysEx has no channel nibble. Keep it on the same SMF track as its attack.
        const auto rack=ports[port].rack[tuningChannel<0 ? message.front()&15u : unsigned(tuningChannel)];
        auto [entry,inserted]=tracks.try_emplace({rack,port});
        auto &track=entry->second;
        if(inserted) {
            const auto text=[&](unsigned char type,const std::string &name) {
                track.data.insert(track.data.end(),{0,0xff,type});
                varlen(track.data,std::uint32_t(name.size()));
                track.data.insert(track.data.end(),name.begin(),name.end());
            };
            text(0x03,d.channels[rack].name);
            text(0x09,"Centweave MIDI Port "+std::to_string(port+1));
            track.data.insert(track.data.end(),{0,0xff,0x21,1,static_cast<unsigned char>(port)});
        }
        if(time<track.prior)throw std::runtime_error("MIDI event time moved backwards");
        varlen(track.data,time-track.prior);
        track.data.insert(track.data.end(),message.begin(),message.end());
        track.prior=time;
    };
    auto cc=[&](std::size_t port,int channel,unsigned controller,unsigned value){
        // State chase can expand a small source into many private voice messages.
        if(++controlWrites>8000000)throw std::runtime_error("MIDI controller state expansion exceeds export capacity");
        write(port,{static_cast<unsigned char>(0xb0|channel),static_cast<unsigned char>(controller),static_cast<unsigned char>(value)});
        ports[port].dirty[channel]=true;
    };
    auto expressionByte=[](double value){return std::clamp(int(std::lround(value*127)),0,127);};
    auto writeExpression=[&](std::size_t port,int channel,bool brightness,int value){
        if(brightness){cc(port,channel,74,unsigned(value));return;}
        if(++controlWrites>8000000)throw std::runtime_error("MIDI expression state expansion exceeds export capacity");
        write(port,{static_cast<unsigned char>(0xd0|channel),static_cast<unsigned char>(value)});
    };
    auto voiceExpression=[&](const Voice &voice,const Controllers *state,bool brightness){
        const double member=brightness?voice.brightness:voice.pressure;
        const int value=member>=0?expressionByte(member):(brightness?64:0);
        const int master=state?(brightness?state->masterBrightness:state->masterPressure):-1;
        if(master<0)return value;
        return brightness?std::clamp(value+master-64,0,127):std::max(value,master);
    };
    auto channelMessage=[&](std::size_t port,int channel,unsigned data1,unsigned data2,MidiControlKind kind){
        if(kind==MidiControlKind::Controller){cc(port,channel,data1,data2);return;}
        if(++controlWrites>8000000)throw std::runtime_error("MIDI program state expansion exceeds export capacity");
        write(port,{static_cast<unsigned char>(0xc0|channel),static_cast<unsigned char>(data1)});ports[port].dirty[channel]=true;
    };
    auto allocate=[&](std::size_t rack) {
        auto &free=freeLanes[rack];
        if(!free.empty()) {
            const auto lane=free.back();free.pop_back();
            return lane;
        }
        if(freshLane>=256u*15)
            throw std::runtime_error("MIDI export exceeds 256 ports / 3840 private rack MIDI lanes");
        const auto port=freshLane/15;
        const int slot=int(freshLane++%15);
        const int channel=slot+(slot>=9);
        if(port==ports.size())ports.emplace_back();
        ports[port].rack[channel]=rack;
        return MidiLane{port,channel};
    };
    auto release=[&](std::size_t port,int channel) {
        freeLanes[ports[port].rack[channel]].emplace_back(port,channel);
    };
    auto reset=[&](std::size_t port,int channel){
        // CC121 alone leaves bank/volume/pan and RPN fine/coarse tuning on many receivers.
        cc(port,channel,64,0);cc(port,channel,66,0);cc(port,channel,120,0);cc(port,channel,121,0);
        for(auto pair:{std::pair{7,100},std::pair{10,64},std::pair{11,127},std::pair{74,64}})cc(port,channel,pair.first,pair.second);
        for(auto pair:{std::pair{101,0},std::pair{100,1},std::pair{6,64},std::pair{38,0},std::pair{100,2},std::pair{6,64},std::pair{101,127},std::pair{100,127}})cc(port,channel,pair.first,pair.second);
    };
    auto program=[&](std::size_t port,int channel,std::size_t instrumentIndex){
        const auto &instrument=d.channels[instrumentIndex];
        const auto selection=initialMidiExportProgram(instrument,result.nativePresetsOmitted);
        cc(port,channel,0,selection.bank/128);cc(port,channel,32,selection.bank%128);
        write(port,{static_cast<unsigned char>(0xc0|channel),static_cast<unsigned char>(selection.program)});
    };
    auto bend=[&](Voice &voice,bool force=false){
        const auto target=midiPitch(voice.hz);
        if(tuningTable){
            const auto value=mts::pitchValue(target);
            if(!value)throw std::runtime_error("Invalid MTS pitch");
            result.maximumPitchErrorCents=std::max(result.maximumPitchErrorCents,std::abs(*value/16384.-target)*100);
            if(bulk || (!force && voice.lastWheel==int(*value)))return;
            voice.lastWheel=int(*value);
            const auto data=mts::tune(voice.key,*value);
            Bytes message{0xf0,static_cast<unsigned char>(data.size()-1)};
            message.insert(message.end(),data.begin()+1,data.end());
            write(voice.port,std::move(message),voice.channel);
            return;
        }
        if(clip){
            const double attack=voice.attack79/512.;
            const auto event=midi2::bend(voice.channel,voice.key,target-attack,voice.range);
            if(!event)throw std::runtime_error("MIDI 2.0 per-note bend exceeds selected range.");
            const auto actual=attack+(double(event->second)/2147483648.-1)*voice.range;
            result.maximumPitchErrorCents=std::max(result.maximumPitchErrorCents,std::abs(actual-target)*100);
            clipWriter.send(time,voice.port,*event);
            return;
        }
        const auto value=MidiBendRange::wheel(target-voice.base,voice.range);
        result.maximumPitchErrorCents=std::max(result.maximumPitchErrorCents,std::abs((voice.base+(double(value)-8192)*voice.range/8192-target)*100));
        // Continuous curves are sampled every audio block. On a held MIDI
        // lane only the changes in the 14-bit value need to go on the wire.
        if(!force && voice.lastWheel==value)return;
        voice.lastWheel=value;
        write(voice.port,{static_cast<unsigned char>(0xe0|voice.channel),static_cast<unsigned char>(value&127),static_cast<unsigned char>(value>>7)});
    };
    auto range=[&](const Voice &v,const Controllers *state){
        if(clip){
            clipWriter.send(time,v.port,midi2::sensitivity(v.channel,v.range));
            return;
        }
        if(tuningTable){
            // RPN 3 selects the program targeted by both MTS message forms.
            cc(v.port,v.channel,101,0);cc(v.port,v.channel,100,3);cc(v.port,v.channel,6,0);
        }else{
            for(auto pair:{std::pair{101,0},std::pair{100,0},std::pair{6,v.range},std::pair{38,0}})cc(v.port,v.channel,pair.first,pair.second);
        }
        // Host range negotiation also overwrites the shared Data Entry bytes. Restore
        // those with a null selector before restoring the user's RPN/NRPN selector;
        // otherwise a later LSB-only update would use our bend range as its MSB.
        if(state){cc(v.port,v.channel,101,127);cc(v.port,v.channel,100,127);cc(v.port,v.channel,6,state->dataMsb);cc(v.port,v.channel,38,state->dataLsb);}
        if(state && state->nrpn){cc(v.port,v.channel,99,state->nrpnMsb);cc(v.port,v.channel,98,state->nrpnLsb);}
        else {cc(v.port,v.channel,101,state?state->rpnMsb:127);cc(v.port,v.channel,100,state?state->rpnLsb:127);}
    };
    auto stateChange=[](Controllers &c,unsigned controller,unsigned value,MidiControlKind kind=MidiControlKind::Controller){
        if(kind==MidiControlKind::ProgramChange){c.history.push_back({controller,0,kind});return;}
        if(controller==122 || controller>=124)throw std::runtime_error("MIDI local/mono/omni channel modes cannot be mapped safely to private microtonal channels");
        if((controller==6 || controller==38 || controller==96 || controller==97) && !c.nrpn && c.rpnMsb==0 && c.rpnLsb==6)
            throw std::runtime_error("Raw MPE zone configuration must be consumed during recording before private-channel MIDI export");
        c.history.emplace_back(controller,value);
        if(controller==64)c.sustain=value;
        if(controller==66)c.sostenuto=value;
        if(controller==101){c.rpnMsb=value;c.nrpn=false;}
        if(controller==100){c.rpnLsb=value;c.nrpn=false;}
        if(controller==6)c.dataMsb=value;
        if(controller==38)c.dataLsb=value;
        if(controller==99){c.nrpnMsb=value;c.nrpn=true;}
        if(controller==98){c.nrpnLsb=value;c.nrpn=true;}
        if(controller==121){c.sustain=c.sostenuto=0;c.rpnMsb=c.rpnLsb=c.nrpnMsb=c.nrpnLsb=127;c.dataMsb=c.dataLsb=0;c.nrpn=false;}
    };
    const auto releaseMessages=midiReleaseMessages(d,cancel);
    auto off=[&](Voice &v,const PlaybackEvent *event=nullptr){if(v.down){
        const auto release=midiReleaseMessage(releaseMessages,event);
        write(v.port,{static_cast<unsigned char>((release.zeroVelocityNoteOn?0x90:0x80)|v.channel),static_cast<unsigned char>(v.key),static_cast<unsigned char>(release.velocity)});v.down=false;
    }};
    auto freeVoice=[&](auto it){release(it->second.port,it->second.channel);return voices.erase(it);};
    const auto dispatch=midiExportDispatch(plan,cancel);
    for(std::size_t i=0;i<dispatch.size();++i){
        if((i&1023u)==0)advanceMidiExport(progress,.45f+.43f*float(i)/float(dispatch.size()));
        const auto &ref=dispatch[i];
        if(!audible(ref.midi?plan.midiEvents[ref.index].channel:plan.events[ref.index].channel))continue;
        cancelled();time=tick(ref.frame);
        if(clip)flushTiming(time);
        // Context lifecycle stays fixed; complete captured note/CC groups use
        // their receipt order, and incomplete groups retain the legacy merge.
        if(ref.midi){
            const auto &e=plan.midiEvents[ref.index];if(e.kind==3)continue;const auto source=address(e.channel,e.address);
            if(e.kind==1){
                const auto [port,channel]=allocate(e.channel);reset(port,channel);program(port,channel,e.channel);
                auto [where,inserted]=controls.emplace(source,Controllers{port,channel});if(!inserted)throw std::runtime_error("Duplicate MIDI controller context");
                for(const auto &m:plan.midiInitial[e.value].prefix){channelMessage(port,channel,m.controller,m.value,m.kind);stateChange(where->second,m.controller,m.value,m.kind);}
                continue;
            }
            auto found=controls.find(source);if(found==controls.end())throw std::runtime_error("MIDI controller context missing");auto &state=found->second;
            if(e.kind==2){
                for(auto it=voices.begin();it!=voices.end();)if(it->second.source==source){auto &v=it->second;off(v);cc(v.port,v.channel,64,0);cc(v.port,v.channel,66,0);it=freeVoice(it);}else ++it;
                cc(state.port,state.channel,64,0);cc(state.port,state.channel,66,0);cc(state.port,state.channel,123,0);
                release(state.port,state.channel);controls.erase(found);continue;
            }
            if(e.kind==4 || e.kind==5){
                const bool brightness=e.kind==5;
                const int value=expressionByte(e.masterValue);
                (brightness?state.masterBrightness:state.masterPressure)=value;
                writeExpression(state.port,state.channel,brightness,value);
                for(const auto &[id,voice]:voices)if(voice.source==source)
                    writeExpression(voice.port,voice.channel,brightness,voiceExpression(voice,&state,brightness));
                continue;
            }
            if(e.messageKind==MidiControlKind::ProgramChange){
                stateChange(state,e.controller,0,e.messageKind);channelMessage(state.port,state.channel,e.controller,0,e.messageKind);
                // Existing private voice channels keep their old presets. New
                // notes replay the ordered state on a freshly allocated channel.
                continue;
            }
            const bool latch=e.controller==66 && state.sostenuto<64 && e.value>=64;
            stateChange(state,e.controller,e.value);cc(state.port,state.channel,e.controller,e.value);
            if(e.controller==121){
                if(state.masterPressure>=0)state.masterPressure=0;
                if(state.masterBrightness>=0)state.masterBrightness=64;
            }
            for(auto it=voices.begin();it!=voices.end();){auto &v=it->second;if(v.source!=source){++it;continue;}
                cc(v.port,v.channel,e.controller,e.value);
                if(latch)v.sostenuto=v.down;
                if((e.controller==66 && e.value<64) || e.controller==121)v.sostenuto=false;
                if(e.controller==120){off(v);it=freeVoice(it);continue;}
                if(e.controller==123)off(v);
                if(e.controller==121 || ((e.controller==6 || e.controller==38 || e.controller==96 || e.controller==97) && !state.nrpn && state.rpnMsb==0 && state.rpnLsb==0)){
                    range(v,&state);bend(v,true);
                    if(e.controller==121){
                        if(v.pressure>=0 || state.masterPressure>=0)writeExpression(v.port,v.channel,false,voiceExpression(v,&state,false));
                        if(v.brightness>=0 || state.masterBrightness>=0)writeExpression(v.port,v.channel,true,voiceExpression(v,&state,true));
                    }
                }
                if(!v.down && state.sustain<64 && !(state.sostenuto>=64 && v.sostenuto))it=freeVoice(it);else ++it;
            }
            continue;
        }
        const auto &e=plan.events[ref.index];
        if(e.expression==3)continue; // MIDI preserves onset velocity.
        if(e.expression){
            if(auto found=voices.find(e.id);found!=voices.end()){
                auto &v=found->second;
                const bool brightness=e.expression==2;
                (brightness?v.brightness:v.pressure)=e.expressionValue;
                const auto state=controls.find(v.source);
                writeExpression(v.port,v.channel,brightness,voiceExpression(v,state==controls.end()?nullptr:&state->second,brightness));
            }
        }else if(e.pitch){if(auto found=voices.find(e.id);found!=voices.end()){found->second.hz=e.hz;bend(found->second);}}
        else if(e.on){
            if(e.velocity<=0)continue;
            const auto [port,channel]=allocate(e.channel);const auto &profile=profiles.at(e.id);
            Voice voice{port,channel,profile.key,profile.range,address(e.channel,e.midi),true,false,e.hz,e.pressure,e.brightness};
            voice.base=profile.base;
            if(tunings)tunings->record(e.id,time,port,channel);
            if(bulk){
                voice.key=tables[port].assign(profile.key,*mts::pitchValue(profile.attack));
                if(voice.key<0)throw std::runtime_error("More than 128 pitches on one MTS port. Choose real-time MTS instead.");
            }else if(tuningTable){
                std::array<bool,128> used{};
                for(const auto &entry:voices)if(entry.second.port==port)used[entry.second.key]=true;
                voice.key=mts::availableKey(profile.key,used);
                if(voice.key<0)throw std::runtime_error("MTS key table full");
            }else if(clip){
                voice.attack79=*midi2::pitch79(profile.attack);
                result.maximumPitchErrorCents=std::max(result.maximumPitchErrorCents,std::abs(voice.attack79/512.-profile.attack)*100);
                clipWriter.send(time,port,midi2::detachAndReset(channel,voice.key));
            }
            const auto state=controls.find(voice.source);const auto *initial=state==controls.end()?nullptr:&state->second;
            if(initial || ports[port].dirty[channel])reset(port,channel);
            program(port,channel,e.channel);
            // Chronological replay preserves dependent RPN/NRPN, 14-bit and channel-mode state.
            if(initial)for(const auto &m:initial->history)channelMessage(port,channel,m.controller,m.value,m.kind);
            if(e.midiProgram){cc(port,channel,0,e.midiProgram->bank/128);cc(port,channel,32,e.midiProgram->bank%128);channelMessage(port,channel,e.midiProgram->program,0,MidiControlKind::ProgramChange);}
            // Program selection may reset sensitivity. Negotiate after the last program and before the wheel.
            range(voice,initial);
            writeExpression(port,channel,false,voiceExpression(voice,initial,false));
            if(e.brightness>=0 || !initial || initial->masterBrightness>=0)
                writeExpression(port,channel,true,voiceExpression(voice,initial,true));
            if(!clip)bend(voice);
            // Cropped pedal-held notes carry the original capture/release flags. Each
            // private channel can restore its own latch without capturing later notes.
            if(initial && e.midiSostenuto && initial->sostenuto>=64)cc(port,channel,66,0);
            if(clip)clipWriter.send(time,port,midi2::note79(channel,voice.key,e.velocity,voice.attack79));
            else write(port,{static_cast<unsigned char>(0x90|channel),static_cast<unsigned char>(voice.key),static_cast<unsigned char>(std::clamp(int(std::lround(e.velocity*127)),1,127))});
            if(initial && e.midiSostenuto && initial->sostenuto>=64){cc(port,channel,66,initial->sostenuto);voice.sostenuto=true;}
            if(e.midiReleased)off(voice);
            voices.emplace(e.id,voice);result.peakVoices=std::max(result.peakVoices,voices.size());
            if(!voice.down && (!initial || (initial->sustain<64 && !(initial->sostenuto>=64 && voice.sostenuto))))freeVoice(voices.find(e.id));
        }else if(auto found=voices.find(e.id);found!=voices.end()){
            auto &v=found->second;off(v,&e);auto state=controls.find(v.source);
            if(state==controls.end() || (state->second.sustain<64 && !(state->second.sostenuto>=64 && v.sostenuto)))freeVoice(found);
        }
    }
    if(!voices.empty() || !controls.empty())throw std::runtime_error("MIDI export contains unterminated notes or controller contexts");
    result.ports=ports.size();
    std::vector<Bytes> encoded;
    encoded.reserve(tracks.size()+tables.size());
    // Dedicated setup tracks precede every performance track at tick zero.
    for(const auto &[port,table]:tables){
        const auto dump=table.dump();
        Bytes setup{0,0xff,0x21,1,static_cast<unsigned char>(port),0,0xf0};
        varlen(setup,std::uint32_t(dump.size()-1));
        setup.insert(setup.end(),dump.begin()+1,dump.end());
        setup.insert(setup.end(),{0,0xff,0x2f,0});
        encoded.push_back(std::move(setup));
    }
    for(auto &[key,track]:tracks) {
        cancelled();
        track.data.insert(track.data.end(),{0,0xff,0x2f,0});
        encoded.push_back(std::move(track.data));
    }
    advanceMidiExport(progress,.92f);
    if(clip){
        flushTiming(UINT32_MAX);
        commitMidiFile(clipWriter.finish(),{},path,cancel,progress,true);
    }else commitMidiFile(timing,encoded,path,cancel,progress);
    result.completed=true;if(report)*report=result;
}
// Expand only the Clips whose held onsets require source history. Each
// occurrence retains its own MIDI context and keeps its original right edge.
static Document projectMidiPreRoll(const Document &original,const std::set<std::string> &expanded,
                                  double &lead,const std::atomic<bool> *cancel){
    Document result=original;
    ExactBeatDifference maximumLead;
    const Clip *first=nullptr;
    for(const auto &clip:original.clips)if(expanded.contains(clip.id)){
        const auto needed=beatDifference(clip.sourceOffset,clip.start);
        if(beatDifferenceLess(maximumLead,needed)){
            maximumLead=needed;
            first=&clip;
        }
    }
    lead=double(maximumLead.whole)+double(maximumLead.numerator)/double(maximumLead.denominator);
    std::optional<Beat> exactLead=Beat{};
    if(first)try{
        exactLead=combineBeat(first->sourceOffset,first->start,-1);
    }catch(const std::invalid_argument &){
        exactLead.reset();
    }

    // Keep exact source coordinates through the projection when they fit the
    // document's Beat type. Reserve rounding for times outside its precision.
    const auto shifted=[&](const Beat &at){
        if(!first)return at;
        if(exactLead)try{
            return combineBeat(at,*exactLead,1);
        }catch(const std::invalid_argument &){}
        return Beat::fromDouble(at.value()+lead);
    };
    result.clips.clear();
    for(const auto &clip:original.clips){
        if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");
        if(!expanded.contains(clip.id)){
            auto copy=clip;
            copy.start=shifted(copy.start);
            result.clips.push_back(std::move(copy));
            continue;
        }
        const double length=clip.length.value(),period=clip.repeat?clip.loopLength.value():length;
        const double sourceOffset=clip.sourceOffset.value();
        const auto cycles=clipCycleCount(clip);
        if(cycles>256)throw std::runtime_error("Source-preserving MIDI export exceeds 256 isolated ports");
        for(unsigned cycle=0;cycle<cycles;++cycle){
            auto copy=clip;
            if(cycle)copy.id=newId();
            std::optional<Beat> start;
            if(exactLead)try{
                const auto origin=combineBeat(clip.start,clip.sourceOffset,-1);
                const auto aligned=combineBeat(origin,*exactLead,1);
                start=cycle?combineBeat(aligned,scaleBeat(clip.loopLength,Beat(cycle)),1):aligned;
            }catch(const std::invalid_argument &){}
            copy.start=start?*start:Beat::fromDouble(clip.start.value()+lead-sourceOffset+double(cycle)*period);
            const auto exactEnd=exactClipSourceEnd(clip,cycle);
            // Rounding the end can include a previously excluded SysEx or controller.
            if(!exactEnd)
                throw std::runtime_error("MIDI audible pre-roll cannot preserve the exact Clip endpoint");
            copy.length=*exactEnd;
            copy.sourceOffset=Beat{};copy.repeat=false;
            result.clips.push_back(std::move(copy));
        }
    }
    if(lead>0){
        result.bpm=TempoMap(original).bpmAt(0);
        for(auto &point:result.tempo)point.at=shifted(point.at);
        for(auto &marker:result.markers)if(marker.patternId.empty())marker.at=shifted(marker.at);
        for(auto &lane:result.automation)for(auto &point:lane.points)point.at=shifted(point.at);
        if(result.loopRange){
            result.loopStart=shifted(result.loopStart);
            result.loopEnd=shifted(result.loopEnd);
        }
    }
    return result;
}
void exportMidi(const Document &original,const std::filesystem::path &path,MidiExportReport *report,
                const std::atomic<bool> *cancel,bool audiblePreRoll,std::atomic<float> *progress){
    exportMidiForReceiver(original,path,{},report,cancel,audiblePreRoll,progress);
}
static void renderMidi(const Document &original,const std::filesystem::path &path,MidiBendRange bendRange,
                       MidiExportReport *report,const std::atomic<bool> *cancel,bool audiblePreRoll,std::atomic<float> *progress,
                       const std::filesystem::path &archive={},MidiTuningBundle bundle={}){
    if(report)*report={};
    bendRange.validate();
    if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");
    advanceMidiExport(progress,.02f);
    const auto projected=projectClipPlayback(original);
    const auto &source=projected?*projected:original;
    std::set<std::string> expanded;
    std::optional<MidiTuningPlan> tunings;
    const auto run=[&](const Document &score,std::set<std::string> *preRoll){
        if(!archive.empty()){
            validate(score);
            try{tunings=planMidiTunings(score,cancel);}
            catch(const PlaybackCompileCancelled &){throw std::runtime_error("MIDI export cancelled");}
        }
        exportMidiOnce(score,path,report,cancel,progress,bendRange,preRoll,tunings?&*tunings:nullptr);
    };
    run(source,audiblePreRoll?&expanded:nullptr);
    double lead=0;
    std::optional<Document> withLead;
    if(!expanded.empty()){
        withLead=projectMidiPreRoll(source,expanded,lead,cancel);
        run(*withLead,nullptr);
        if(report){report->expandedPreRollClips=expanded.size();report->preRollLeadBeats=lead;}
    }
    if(tunings)writeMidiTuningZip(withLead?*withLead:source,path,archive,*tunings,bundle,lead,cancel);
    advanceMidiExport(progress,1.f);
}
void exportMidiForReceiver(const Document &original,const std::filesystem::path &path,MidiBendRange bendRange,
                           MidiExportReport *report,const std::atomic<bool> *cancel,bool audiblePreRoll,std::atomic<float> *progress){
    renderMidi(original,path,bendRange,report,cancel,audiblePreRoll,progress);
}
void exportMidiBundle(const Document &document,const std::filesystem::path &archive,MidiBendRange mode,
                      MidiTuningBundle bundle,MidiExportReport *report,const std::atomic<bool> *cancel,
                      bool audiblePreRoll,std::atomic<float> *progress){
    if(report)*report={};
    if(mode.format==MidiFileFormat::Pitch79)throw std::invalid_argument("Tuning packages require MIDI 1.0.");
    // MTS would replace the receiver's external scale. All packages use
    // mapped note numbers and residual wheels, including static MTS requests.
    mode.validate();
    mode.format=MidiFileFormat::Compatible;
    if(std::filesystem::exists(archive))throw std::runtime_error("Output exists; choose a new filename");
    const auto midi=archive.parent_path()/(newId()+".mid");
    struct Cleanup {
        std::filesystem::path file;
        ~Cleanup(){std::error_code ec;std::filesystem::remove(file,ec);}
    } cleanup{midi};
    try {
        renderMidi(document,midi,mode,report,cancel,audiblePreRoll,progress,archive,bundle);
    } catch(...) {
        if(report)report->completed=false;
        throw;
    }
}
bool exportProject(const Document &d, const std::filesystem::path &root,
                   const std::filesystem::path &out, const std::atomic<bool> *cancel,
                   ExportOptions options) {
    if (options.masteringReport) *options.masteringReport = {};
    const auto progress = [&](float value) {
        if (options.progress) options.progress->store(value, std::memory_order_relaxed);
    };
    auto extension = out.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    if (extension == ".midi2") {
        exportMidiForReceiver(d,out,{0,MidiFileFormat::Pitch79},options.midiReport,cancel,options.audibleMidiPreRoll,options.progress);
        return false;
    }
    if (extension == ".mid" || extension == ".midi") {
        exportMidi(d, out, options.midiReport, cancel, options.audibleMidiPreRoll, options.progress);
        return false;
    }
    const bool flac = extension == ".flac", wavFile = extension == ".wav";
    const bool ogg = extension == ".ogg", mp3 = extension == ".mp3", aac = extension == ".m4a";
    if (!wavFile && !flac && !ogg && !mp3 && !aac)
        throw std::runtime_error("Choose WAV, FLAC, OGG, MP3, M4A or MIDI extension");
    std::filesystem::path executable;
    if (!wavFile) {
        executable = findExecutable("ffmpeg");
        if (executable.empty())
            throw std::runtime_error("FLAC, OGG, MP3 and M4A export require FFmpeg on PATH");
    }
    if (std::filesystem::exists(out))
        throw std::runtime_error("Output exists; choose a new filename");
    if (flac && ((options.flacEncoding != WavEncoding::Pcm16 && options.flacEncoding != WavEncoding::Pcm24) ||
                 options.flacCompression < 0 || options.flacCompression > 12))
        throw std::invalid_argument("Invalid FLAC encoding settings");
    if (!wavFile && !flac && options.lossyBitrateKbps != 0 &&
        (options.lossyBitrateKbps < 64 || options.lossyBitrateKbps > 320))
        throw std::invalid_argument("Invalid audio bitrate");

    std::optional<Document> bypassed;
    if (!options.masterEffects || !options.insertEffects) {
        bypassed = d;
        for (std::size_t bus = 0; bus < bypassed->mixer.size(); ++bus) {
            if (bus == 0 ? options.masterEffects : options.insertEffects) continue;
            auto &strip = bypassed->mixer[bus];
            strip.eqEnabled = strip.compressorEnabled = strip.delayEnabled =
                strip.reverbEnabled = strip.limiterEnabled = false;
            for (auto &effect : strip.effects) effect.enabled = false;
        }
        // Keep point times: automation can extend the arrangement beyond its last clip.
        // An enabled switch curve otherwise overrides the strip's bypass during render.
        for (auto &lane : bypassed->automation) {
            const auto target = builtinEffectTarget(lane.parameter);
            if (!target || !builtinEffectControl(target->parameter).toggle) continue;
            if (target->bus == 0 ? options.masterEffects : options.insertEffects) continue;
            for (auto &point : lane.points) point.value = 0;
        }
    }
    const auto &score = bypassed ? *bypassed : d;
    const auto tailSeconds = options.toBeat == -1 ? options.tailSeconds : 0.;
    const bool automaticTail = options.toBeat == -1 && options.automaticTail;
    const auto renderWav = [&](const auto &path, WavEncoding encoding) {
        return exportWav(score, root, path, options.sampleRate, cancel, tailSeconds, encoding, automaticTail,
            options.silenceThresholdDb, options.silenceWindowSeconds, options.mainThreadTasks,
            options.workerExecutable, options.fromBeat, options.toBeat, options.audioChannels, options.progress);
    };
    AudioMasteringReport masteringReport;
    const auto render = [&](const std::filesystem::path &destination, WavEncoding encoding) {
        auto processing = options.mastering;
        if (encoding == WavEncoding::Float32) processing.dither = ExportDither::None;
        validateMastering(processing, encoding);
        if (!processing.enabled()) return renderWav(destination, encoding);
        auto source = destination;
        source += ".unmastered.wav";
        if (std::filesystem::exists(source))
            throw std::runtime_error("Temporary mastering file exists; choose a new filename");
        struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}} cleanup{source};
        const bool tail = renderWav(source, WavEncoding::Float32);
        progress(.87f);
        masteringReport = masterAudioFile(source, destination, encoding, processing, cancel);
        return tail;
    };
    if (wavFile) {
        const bool tail = render(out, options.wavEncoding);
        if (options.masteringReport) *options.masteringReport = masteringReport;
        progress(1);
        return tail;
    }

    auto wav = out;
    wav += ".render.wav";
    auto encoded = out;
    encoded += ".encoded";
    encoded += out.extension();
    if (std::filesystem::exists(wav) || std::filesystem::exists(encoded))
        throw std::runtime_error("Temporary export file exists; choose a new filename");
    struct Cleanup {
        std::filesystem::path a, b;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove(a, ec);
            std::filesystem::remove(b, ec);
        }
    } cleanup{wav, encoded};

    const bool tail = render(wav, flac ? options.flacEncoding : WavEncoding::Float32);
    progress(.92f);
    std::vector<std::string> arguments{"-nostdin", "-hide_banner", "-loglevel", "error", "-n", "-i", pathToUtf8(wav)};
    if (flac) {
        const bool pcm16 = options.flacEncoding == WavEncoding::Pcm16;
        arguments.insert(arguments.end(), {"-c:a", "flac", "-compression_level", std::to_string(options.flacCompression),
            "-sample_fmt", pcm16 ? "s16" : "s32", "-bits_per_raw_sample", pcm16 ? "16" : "24"});
    } else {
        arguments.insert(arguments.end(), {"-c:a", ogg ? "libvorbis" : mp3 ? "libmp3lame" : "aac"});
        if (ogg && options.lossyBitrateKbps == 0) arguments.insert(arguments.end(), {"-q:a", "5"});
        else arguments.insert(arguments.end(), {"-b:a", std::to_string(options.lossyBitrateKbps ? options.lossyBitrateKbps : 192) + "k"});
        // A single audio page can lose the Vorbis start/end trim on reimport.
        // Split short renders into packet-sized pages. Long files already have
        // multiple pages and should keep the normal muxer overhead.
        if (ogg && std::filesystem::file_size(wav) <= 2ull * options.sampleRate * options.audioChannels * sizeof(float))
            arguments.insert(arguments.end(), {"-page_duration", "1"});
        if (mp3 || aac) {
            const auto rate=std::to_string(std::min(options.sampleRate,48000));
            arguments.insert(arguments.end(), {"-ar", rate});
            // MP4's default millisecond timebase rounds short selections.
            if (aac) arguments.insert(arguments.end(), {"-movie_timescale", rate});
        }
    }
    arguments.push_back(pathToUtf8(encoded));
    const auto encoder = runProcess(executable, arguments, 0, cancel);
    if (!encoder.started) throw std::runtime_error("Cannot start FFmpeg encoder");
    if (encoder.cancelled || (cancel && cancel->load())) throw std::runtime_error("Export cancelled");
    if (encoder.exitCode || !std::filesystem::exists(encoded))
        throw std::runtime_error("FFmpeg export failed; check installed encoders");
    if (std::filesystem::exists(out)) throw std::runtime_error("Output exists; choose a new filename");
    std::filesystem::rename(encoded, out);
    masteringReport.preLossyEncoding = !flac;
    if (options.masteringReport) *options.masteringReport = masteringReport;
    progress(1);
    return tail;
}
} // namespace cw
