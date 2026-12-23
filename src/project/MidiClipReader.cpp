// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/MidiImport.h"

// M2-116 MIDI Clip File, M2-104 Universal MIDI Packets, big-endian on disk.
namespace cw::midi_import {
namespace {
using Tick=ImportedMidi::Tick;
struct Voice {
    std::size_t index;
    unsigned generation;
    double pitch;
};
struct Key {
    std::deque<Voice> held;
    std::optional<double> pitch;
    double bend=0;
    unsigned generation=0;
};
struct ChannelState {
    std::map<unsigned,Key> keys;
    double wheel=0,wheelRange=2,noteRange=48,pressure=0;
    unsigned rpn=16383,rangeMsb=2,rangeLsb=0;
};
class ClipReader {
    ImportedMidi midi;
    Tick tick=0;
    std::size_t packets=0,order=0,work=0;
    std::map<unsigned,std::size_t> groups;
    std::map<unsigned,ChannelState> channels;
    bool started=false,ended=false;

    ImportedMidi::Track &trackFor(unsigned group) {
        auto [it,added]=groups.try_emplace(group,midi.tracks.size());
        if(added)midi.tracks.push_back({"MIDI 2.0 / "+std::to_string(group+1)});
        return midi.tracks[it->second];
    }
    static double offset(const ChannelState &s,const Key &key,const Voice &voice) {
        return voice.pitch+100.*(s.wheel*s.wheelRange+(key.generation==voice.generation ? key.bend*s.noteRange : 0.));
    }
    void pressure(ImportedMidi::Note &note,double value) {
        auto &curve=note.pressure;
        const Beat at(std::int64_t(tick-note.start),midi.division);
        if(!curve.empty() && curve.back().at==at)curve.back().value=value;
        else {
            if(curve.empty() && tick>note.start)curve.push_back({Beat{},0,true});
            if(curve.size()>=4096)throw std::runtime_error("MIDI pressure curves exceed import capacity.");
            curve.push_back({at,value,true});
        }
    }
    void voiceMessage(std::uint32_t word,std::uint32_t data) {
        const unsigned group=(word>>24)&15,channel=(word>>16)&15,kind=(word>>20)&15;
        const unsigned a=(word>>8)&255,b=word&255;
        const bool legacy=word>>28==2;
        if((legacy && (kind<8 || a>127 || b>127)) || (kind!=12 && a>127))
            throw std::runtime_error("Invalid MIDI channel data.");
        auto &s=channels[group*16+channel];
        auto &track=trackFor(group);
        auto &key=s.keys[a];
        const auto control=[&](unsigned number,unsigned value,bool program=false) {
            if(number>127 || value>127)throw std::runtime_error("Invalid MIDI channel data.");
            if(++order>1000000)throw std::runtime_error("MIDI file has too many events.");
            track.controls.push_back({tick,channel,number,value,program,group,order});
        };
        // Limit both generated points and work for long chords with dense controllers.
        const auto update=[&](bool perKey,std::optional<double> force={},bool setPitch=false) {
            for(auto &[index,k]:s.keys) {
                if(perKey && index!=a)continue;
                for(auto &v:k.held) {
                    if(++work>1000000)throw std::runtime_error("MIDI pitch curves exceed import capacity.");
                    if(perKey && v.generation!=k.generation)continue;
                    auto &n=track.notes[v.index];
                    if(force){pressure(n,*force);continue;}
                    if(setPitch)v.pitch=(k.pitch.value_or(index)-index)*100.;
                    const auto delta=offset(s,k,v)-n.cents;
                    const auto time=tick-n.start;
                    if(!n.pitch.empty() && n.pitch.back().at==time)n.pitch.back().cents=delta;
                    else if(delta!=(n.pitch.empty()?0.:n.pitch.back().cents)) {
                        if(n.pitch.size()>=4095)throw std::runtime_error("MIDI pitch curves exceed import capacity.");
                        n.pitch.push_back({time,delta});
                    }
                }
            }
        };
        if(kind==9 && (!legacy || b)) {
            const double velocity=legacy ? b/127. : std::max(1u,data>>16)/65535.;
            const double pitch=!legacy && b==3 ? (data&65535)/512. : key.pitch.value_or(a);
            Voice v{track.notes.size(),key.generation,(pitch-a)*100.};
            key.held.push_back(v);
            track.notes.push_back({tick,0,channel,a,legacy?b:std::max(1u,data>>25),++order});
            auto &n=track.notes.back();
            n.port=group;n.normalizedVelocity=velocity;
            n.attributeCents=v.pitch;n.cents=offset(s,key,v);
            if(s.pressure)pressure(n,s.pressure);
        } else if(kind==8 || kind==9) {
            if(key.held.empty())return;
            auto &n=track.notes[key.held.front().index];
            key.held.pop_front();
            n.end=tick;n.offOrder=++order;n.releaseVelocity=legacy?b:data>>25;
            n.zeroVelocityNoteOn=legacy && kind==9;
            if(!n.pitch.empty() && n.pitch.back().at==n.end-n.start)n.pitch.pop_back();
            if(!n.pressure.empty() && n.pressure.back().at==Beat(std::int64_t(n.end-n.start),midi.division))
                n.pressure.pop_back();
        } else if(kind==0 && b==3) {
            key.pitch=data/33554432.;update(true,{},true);
        } else if(kind==6) {
            key.bend=data/2147483648.-1.;update(true);
        } else if(kind==15) {
            // Detach before resetting: let the previous voice keep its pitch.
            if(b&2) {
                for(auto &v:key.held) {
                    if(++work>1000000)throw std::runtime_error("MIDI pitch curves exceed import capacity.");
                    if(v.generation==key.generation)v.pitch+=key.bend*s.noteRange*100.;
                }
                ++key.generation;
            }
            if(b&1){key.pitch.reset();key.bend=0;update(true,{},true);}
        } else if(kind==14) {
            s.wheel=legacy ? (int(a|(b<<7))-8192)/8192. : data/2147483648.-1.;
            update(false);
        } else if(kind==10)update(true,legacy ? b/127. : data/double(UINT32_MAX));
        else if(kind==13) {
            s.pressure=legacy ? a/127. : data/double(UINT32_MAX);
            update(false,s.pressure);
        } else if(kind==12) {
            if(!legacy && (b&1)){control(0,(data>>8)&255);control(32,data&255);}
            control(legacy?a:data>>24,0,true);
        } else if(kind==11) {
            const unsigned value=legacy?b:data>>25;
            control(a,value);
            if(a==101)s.rpn=(value<<7)|(s.rpn&127);
            else if(a==100)s.rpn=(s.rpn&16256)|value;
            else if(a==98 || a==99)s.rpn=16383;
            else if(a==121){s.wheel=0;s.rpn=16383;s.pressure=0;update(false);update(false,0.);}
            else if(s.rpn==0 && (a==6 || a==38)) {
                (a==6?s.rangeMsb:s.rangeLsb)=value;
                s.wheelRange=s.rangeMsb+std::min(s.rangeLsb,99u)/100.;update(false);
            }
        } else if(kind==2 && a==0 && b==7) {
            s.noteRange=data/33554432.;update(false);
        } else if(kind==2 || kind==3) {
            if(kind==2 && !a && !b) {
                s.wheelRange=data/33554432.;update(false);
            }
            control(kind==2?101:99,a);control(kind==2?100:98,b);
            control(6,data>>25);control(38,(data>>18)&127);
        }
    }
public:
    ImportedMidi read(Reader reader) {
        constexpr unsigned lengths[]{1,1,1,2,2,4,1,1,2,2,2,3,3,4,4,4};
        while(!reader.empty()) {
            if(ended || ++packets>2000000 || order>=1000000)throw std::runtime_error("Invalid or oversized MIDI Clip.");
            const auto word=reader.number(4),type=word>>28;
            const auto size=lengths[type];
            const unsigned data=size>1 ? reader.number(4) : 0;
            if(size>2)reader.take((size-2)*4);
            if(type==0) {
                const auto op=(word>>20)&15;
                if(op==3) {
                    if(midi.division || started || !(word&65535))throw std::runtime_error("Invalid MIDI Clip division.");
                    midi.division=word&65535;
                } else if(op==4 && started) {
                    tick+=word&0xfffff;
                    if(tick>=Tick(midi.division)*1000000)throw std::runtime_error("MIDI timeline exceeds project limits.");
                }
            } else if(word==0xf0200000) {
                if(started || !midi.division)throw std::runtime_error("Invalid MIDI Clip start.");
                started=true;
            } else if(word==0xf0210000)ended=true;
            else if(type==13 && (word&0xffff)==0) {
                if(!data)throw std::runtime_error("Invalid MIDI tempo.");
                midi.tempo[tick]=6000000000./data;
            } else if(type==13 && (word&0xffff)==1) {
                const unsigned num=data>>24,exp=(data>>16)&255;
                if(num && num<=32 && exp<=6)midi.meters[tick]={int(num),1<<exp};
            } else if(type==2 || type==4) {
                if(!midi.division || (!started && ((word>>20)&15)==9))throw std::runtime_error("Invalid MIDI Clip header.");
                voiceMessage(word,data);
            }
        }
        if(!started || !ended)throw std::runtime_error("Missing MIDI Clip boundary.");
        for(auto &track:midi.tracks) {
            for(auto &note:track.notes)if(!note.offOrder)note.end=std::max(tick,note.start+1);
            std::erase_if(track.notes,[](const auto &n){return n.start==n.end;});
        }
        return std::move(midi);
    }
};
} // namespace

ImportedMidi readMidiClip(Reader reader) {
    return ClipReader{}.read(reader);
}
} // namespace cw::midi_import
