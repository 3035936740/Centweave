// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Model.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace cw {
struct ImportedMidi {
    using Tick = std::uint64_t;
    struct Note {
        Tick start, end;
        unsigned channel, key, velocity;
        std::uint64_t order = 0;
        double cents = 0;
        struct PitchPoint {Tick at; double cents;};
        std::vector<PitchPoint> pitch;
        unsigned port=0;
        std::uint64_t offOrder=0;
        unsigned releaseVelocity=0;
        bool zeroVelocityNoteOn=false;
        std::vector<NoteExpressionPoint> pressure;
        double attributeCents=0; // Absolute UMP pitch relative to the note index, not a wheel offset.
        double normalizedVelocity=-1;
    };
    struct Control {Tick at; unsigned channel, number, value; bool program; unsigned port=0; std::uint64_t order=0;};
    struct Bend {Tick at; unsigned channel; double cents; std::uint64_t order = 0;};
    struct Track {
        std::string name;
        std::vector<Note> notes;
        std::vector<Control> controls;
        std::vector<Bend> bends;
        std::string tuningText;
        std::string instrumentName;
    };
    struct Meter {int numerator, denominator;};
    unsigned division = 0;
    std::vector<Track> tracks;
    std::map<Tick, double> tempo;
    std::map<Tick, Meter> meters;
};

namespace midi_import {
using Byte = std::uint8_t;
struct PitchEvent {
    ImportedMidi::Tick at;
    std::size_t track;
    std::uint64_t order;
    unsigned kind, channel, first, second;
    unsigned port;
};
class Reader {
    std::span<const Byte> remaining_;
public:
    explicit Reader(std::span<const Byte> data) : remaining_(data) {}
    bool empty() const {return remaining_.empty();}
    std::span<const Byte> take(std::size_t size) {
        if(size > remaining_.size())throw std::runtime_error("Truncated MIDI file.");
        const auto result = remaining_.first(size);
        remaining_ = remaining_.subspan(size);
        return result;
    }
    unsigned number(unsigned size) {
        unsigned result = 0;
        for(const auto byte : take(size))result = (result << 8) | byte;
        return result;
    }
    unsigned byte() {return number(1);}
    unsigned delta() {
        unsigned value = 0;
        for(int i = 0; i < 4; ++i) {
            const auto digit = byte();
            value = (value << 7) | (digit & 127);
            if(!(digit & 128))return value;
        }
        throw std::runtime_error("Invalid MIDI variable-length value.");
    }
    bool tag(std::string_view name) {
        const auto bytes = take(name.size());
        return std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()) == name;
    }
};

inline void readTrack(Reader reader, ImportedMidi &midi, ImportedMidi::Track &track, std::size_t &eventCount,
                      std::size_t trackIndex, std::vector<PitchEvent> &pitchEvents) {
    using Tick = ImportedMidi::Tick;
    struct Onset {Tick at; unsigned velocity; std::uint64_t order; unsigned port;};
    std::map<unsigned, std::deque<Onset>> active;
    unsigned running = 0;
    Tick tick = 0;
    unsigned port=0;
    while(!reader.empty()) {
        if(++eventCount > 1000000)throw std::runtime_error("MIDI file has too many events.");
        tick += reader.delta();
        if(tick >= Tick(midi.division) * 1000000)throw std::runtime_error("MIDI timeline exceeds project limits.");
        unsigned status = reader.byte();
        if(status == 0xff) {
            const auto type = reader.byte();
            const auto data = reader.take(reader.delta());
            if(type == 0x2f) {
                if(!data.empty())throw std::runtime_error("Invalid MIDI end-of-track event.");
                break;
            }
            if((type == 3 && track.name.empty()) || (type == 4 && tick == 0 && track.instrumentName.empty())) {
                // Legacy MIDI names need not use UTF-8. Retain printable ASCII.
                auto &name = type == 3 ? track.name : track.instrumentName;
                for(const auto ch : data) {
                    if(name.size() == 120)break;
                    if(ch >= 32 && ch < 127)name.push_back(char(ch));
                }
            }
            // Retuning programs sometimes spell a scale one lyric event at a time.
            if ((type==1 || type==3 || type==5 || type==6) && track.tuningText.size()<8192) {
                track.tuningText += ' ';
                for (const auto byte : data) {
                    if (track.tuningText.size()>=8192) break;
                    track.tuningText += byte>=32 && byte<127 ? char(byte) : ' ';
                }
            }
            if(type == 0x51 && data.size() == 3) {
                const auto period = (unsigned(data[0]) << 16) | (unsigned(data[1]) << 8) | data[2];
                if(!period)throw std::runtime_error("Invalid MIDI tempo.");
                midi.tempo[tick] = 60000000. / period;
            }
            if(type == 0x58 && data.size() == 4 && data[0] > 0 && data[0] <= 32 && data[1] <= 6)
                midi.meters[tick] = {data[0], 1 << data[1]};
            if(type == 0x21 && data.size()==1)port=data[0];
            continue;
        }
        if(status == 0xf0 || status == 0xf7) {
            running = 0;
            reader.take(reader.delta());
            continue;
        }
        unsigned first;
        if(status < 128) {
            if(!running)throw std::runtime_error("Invalid MIDI running status.");
            first = status;
            status = running;
        } else {
            if(status >= 0xf0)throw std::runtime_error("Unsupported MIDI status.");
            running = status;
            first = reader.byte();
        }
        const unsigned kind = status >> 4, channel = status & 15;
        const unsigned second = kind == 0xc || kind == 0xd ? 0 : reader.byte();
        if(first >= 128 || second >= 128)throw std::runtime_error("Invalid MIDI channel data.");
        if(kind == 9 && second)active[(port * 16 + channel) * 128 + first].push_back({tick, second,eventCount,port});
        else if(kind == 8 || kind == 9) {
            const auto found = active.find((port * 16 + channel) * 128 + first);
            if(found == active.end())continue;
            const auto on = found->second.front();
            found->second.pop_front();
            if(found->second.empty())active.erase(found);
            if (tick == on.at) continue; // A completed zero-length note has no sounding interval.
            track.notes.push_back({on.at, tick, channel, first, on.velocity,on.order});
            auto &note=track.notes.back();
            note.port=on.port;
            note.offOrder=eventCount;
            note.releaseVelocity=second;
            note.zeroVelocityNoteOn=kind==9;
        } else if(kind == 0xb || kind == 0xc) {
            track.controls.push_back({tick, channel, first, second, kind == 0xc,port,eventCount});
            if(kind == 0xb)pitchEvents.push_back({tick,trackIndex,eventCount,kind,channel,first,second,port});
        } else if(kind == 0xe || kind == 0xa || kind == 0xd) {
            pitchEvents.push_back({tick,trackIndex,eventCount,kind,channel,first,second,port});
        }
    }
    for(const auto &[key, onsets] : active) for(const auto &on : onsets) {
        track.notes.push_back({on.at, std::max(tick, on.at + 1), (key / 128) % 16, key % 128, on.velocity,on.order});
        track.notes.back().port=on.port;
    }
}

// Channel pressure persists until changed. Poly pressure belongs only to
// keys already down. When both address a voice, the latest event wins.
inline void resolvePressure(ImportedMidi &midi,const std::vector<PitchEvent> &events){
    using Position=std::pair<ImportedMidi::Tick,std::uint64_t>;
    struct Point {Position position;unsigned value;};
    using Lane=std::vector<Point>;
    std::map<unsigned,Lane> channels,keys;
    for(const auto &e:events){
        const auto address=e.port*16+e.channel;
        if(e.kind==0xa)keys[address*128+e.first].push_back({{e.at,e.order},e.second});
        else if(e.kind==0xd || (e.kind==0xb && e.first==121))
            channels[address].push_back({{e.at,e.order},e.kind==0xd?e.first:0});
    }
    if(channels.empty() && keys.empty())return;
    const Lane empty;
    const auto find=[&](const auto &lanes,unsigned address)->const Lane &{
        const auto it=lanes.find(address);
        return it==lanes.end()?empty:it->second;
    };
    std::size_t count=0;
    for(auto &track:midi.tracks)for(auto &note:track.notes){
        const auto address=note.port*16+note.channel;
        const auto &channel=find(channels,address);
        const auto &key=find(keys,address*128+note.key);
        const Position start{note.start,note.order};
        auto c=std::ranges::upper_bound(channel,start,{},&Point::position);
        auto k=std::ranges::upper_bound(key,start,{},&Point::position);
        auto add=[&](ImportedMidi::Tick tick,unsigned value){
            if(++count>1000000)throw std::runtime_error("MIDI pressure curves exceed import capacity.");
            auto &curve=note.pressure;
            const Beat at(std::int64_t(tick-note.start),midi.division);
            if(!curve.empty() && curve.back().at==at)curve.back().value=value/127.;
            else {
                if(curve.empty() && tick>note.start)curve.push_back({Beat{},0,true});
                if(curve.size()>=4096)throw std::runtime_error("MIDI pressure curves exceed import capacity.");
                curve.push_back({at,value/127.,true});
            }
        };
        if(c!=channel.begin() && std::prev(c)->value)add(note.start,std::prev(c)->value);
        while(c!=channel.end() || k!=key.end()){
            const auto &next=k==key.end() || (c!=channel.end() && c->position<k->position)?*c++:*k++;
            if(next.position.first>=note.end)break;
            add(next.position.first,next.value);
        }
    }
}

inline void resolvePitch(ImportedMidi &midi, std::vector<PitchEvent> events) {
    using Position = std::pair<ImportedMidi::Tick,std::uint64_t>;
    std::ranges::stable_sort(events,{},[](const auto &e){return Position{e.at,e.order};});
    if(std::ranges::any_of(events,[](const auto &e){return e.kind==0xa || e.kind==0xd;}))
        resolvePressure(midi,events);
    struct State {
        unsigned rpnMsb=127,rpnLsb=127,semitones=2,cents=0,value=8192;
        double offset=0;
    };
    using Address=std::pair<unsigned,unsigned>; // A MIDI port owns its sixteen channel bend states.
    std::map<Address,State> states;
    std::map<Address,std::vector<ImportedMidi::Bend>> lanes;
    for (const auto &e : events) {
        if(e.kind!=0xe && e.kind!=0xb)continue;
        const Address address{e.port,e.channel};
        auto &s = states[address];
        if (e.kind == 0xe) s.value=e.first | (e.second << 7);
        else if (e.first==101) s.rpnMsb=e.second;
        else if (e.first==100) s.rpnLsb=e.second;
        else if (e.first==98 || e.first==99) s.rpnMsb=s.rpnLsb=127;
        else if (e.first==121) {s.value=8192;s.rpnMsb=s.rpnLsb=127;}
        else if (s.rpnMsb==0 && s.rpnLsb==0) {
            if (e.first==6) s.semitones=e.second;
            if (e.first==38) s.cents=std::min(e.second,99u);
        }
        const double offset=(int(s.value)-8192)*(double(s.semitones*100+s.cents)/8192.);
        if (offset==s.offset) continue;
        s.offset=offset;
        const ImportedMidi::Bend bend{e.at,e.channel,offset,e.order};
        lanes[address].push_back(bend);
        midi.tracks[e.track].bends.push_back(bend);
    }
    std::size_t points=0;
    for (auto &track : midi.tracks) for (auto &note : track.notes) {
        const auto &lane=lanes[{note.port,note.channel}];
        auto next=std::ranges::upper_bound(lane,Position{note.start,note.order},{},
            [](const auto &b){return Position{b.at,b.order};});
        note.cents=next==lane.begin() ? 0. : std::prev(next)->cents;
        double prior=note.cents;
        for (;next!=lane.end() && next->at<note.end;++next) {
            if (next->cents==prior) continue;
            if (++points>1000000 || note.pitch.size()>=4095)
                throw std::runtime_error("MIDI pitch curves exceed import capacity.");
            if (!note.pitch.empty() && note.pitch.back().at==next->at-note.start)
                note.pitch.back().cents=next->cents-note.cents;
            else note.pitch.push_back({next->at-note.start,next->cents-note.cents});
            prior=next->cents;
        }
    }
}
// A plain Scala scale has no MIDI key numbers. Middle C is the default unison,
// adjacent keys advance one degree, including below the starting key.
// Files with an explicit keyboard map carry their own absolute reference.
struct KeyTuning {
    std::array<std::optional<double>,128> keys{};
    bool absolute;
    explicit KeyTuning(const TuningScale &scale,int unisonKey=60):absolute(scale.keyboardMapping.has_value()){
        if(absolute){
            for(const auto &[key,hz]:mappedKeyFrequencies(scale))keys.at(key)=hz;
        }else{
            const auto degrees=scaleCents(scale);
            const int count=int(degrees.size())-1;
            if(!scale.periodic() || count<1)throw std::runtime_error("Invalid tuning scale");
            for(int key=0;key<128;++key){
                const int step=key-unisonKey;
                const int degree=(step%count+count)%count;
                keys[key]=scale.rootCents+degrees[degree]+((step-degree)/count)*degrees.back();
            }
        }
    }
    std::optional<Pitch> pitch(unsigned key,double bend) const {
        const auto &value=keys.at(key);
        if(!value)return {};
        if(absolute)return Pitch{PitchBinding::AbsoluteHz,*value*std::exp2(bend/1200.)};
        return Pitch::relative(*value+bend);
    }
};
} // namespace midi_import

// Materialize the sounding onset and preserve subsequent channel bends as per-note steps.
inline Note importedMidiNote(const ImportedMidi::Note &source, unsigned division, const std::string &channel,
                             bool foldInitialBend=true, const midi_import::KeyTuning *tuning=nullptr) {
    Note note;
    note.id=newId();
    note.channelId=channel;
    note.start=Beat(std::int64_t(source.start),division);
    note.duration=Beat(std::int64_t(source.end-source.start),division);
    // resolvePitch stores the bend before Note On in cents and subsequent
    // changes relative to it. A later event at the same tick wins at time zero.
    const bool atStart=!source.pitch.empty() && source.pitch.front().at==0;
    const double initial=source.cents+(atStart?source.pitch.front().cents:0.);
    const double base=foldInitialBend?initial:source.attributeCents;
    note.pitch=Pitch::relative((int(source.key)-69)*100.+base);
    if(tuning){
        if(auto pitch=tuning->pitch(source.key,base))note.pitch=*pitch;
        else note.muted=true; // Keep timing and original MIDI pitch for unassigned KBM keys.
    }
    note.velocity=source.normalizedVelocity>=0 ? source.normalizedVelocity : source.velocity/127.;
    note.pressureCurve=source.pressure;
    note.midiChannel=source.channel;
    if(!atStart && (!source.pitch.empty() || initial!=base))
        note.pitchCurve.push_back({Beat{},initial-base,true});
    for(const auto &point:source.pitch)
        note.pitchCurve.push_back({Beat(std::int64_t(point.at),division),source.cents+point.cents-base,true});
    return note;
}

namespace midi_import {
// A format-1 file can put the program, pedals and mix on another track.
// Keep musical tracks separate, but share the state of each port/channel.
struct Lane {
    std::size_t track;
    unsigned port,channel;
    std::vector<const ImportedMidi::Note *> notes;
    std::vector<const ImportedMidi::Control *> controls;
};

// FF 04 is descriptive text, never a path to load. Only use the bundled
// single-preset bank when explicitly named and compatible with the whole lane.
inline constexpr auto dancePianoAsset = "resources/soundfonts/Release_Cut_VCSL.sf2";
inline bool namesDancePiano(const ImportedMidi::Track &track) {
    return track.instrumentName == "Release Cut VCSL";
}
inline bool usesDancePiano(const ImportedMidi &midi, const Lane &lane) {
    return lane.channel != 9 && namesDancePiano(midi.tracks[lane.track]) &&
        std::ranges::none_of(lane.controls,[](const auto *c) {
            return c->program ? c->number != 0 : (c->number == 0 || c->number == 32) && c->value != 0;
        });
}
inline std::vector<Lane> lanes(const ImportedMidi &midi,int selectedTrack,
                               const std::array<bool,16> &enabled,bool combineTracks,bool programs){
    using Key=std::pair<std::size_t,unsigned>;
    std::map<Key,Lane> result;
    std::map<unsigned,std::vector<Lane *>> destinations;
    const auto get=[&](std::size_t i,unsigned port,unsigned channel)->Lane &{
        const auto address=port*16+channel;
        auto [it,added]=result.try_emplace(Key{combineTracks?0:i,address},Lane{i,port,channel});
        if(added)destinations[address].push_back(&it->second);
        return it->second;
    };
    const auto selected=[&](std::size_t i){return !selectedTrack || std::size_t(selectedTrack)==i+1;};
    for(std::size_t i=0;i<midi.tracks.size();++i)if(selected(i))
        for(const auto &n:midi.tracks[i].notes)if(enabled[n.channel])get(i,n.port,n.channel).notes.push_back(&n);
    std::size_t count=0;
    for(std::size_t i=0;i<midi.tracks.size();++i)for(const auto &c:midi.tracks[i].controls){
        if(!enabled[c.channel] || (!programs && (c.program || c.number==0 || c.number==32)))continue;
        auto &targets=destinations[c.port*16+c.channel];
        if(targets.empty()){
            if(!selected(i))continue;
            get(i,c.port,c.channel);
        }
        if(!selected(i) && targets.front()->notes.empty())continue;
        for(auto *target:targets){
            if(++count>65536)throw std::runtime_error("MIDI controller event limit exceeded");
            target->controls.push_back(&c);
        }
    }
    std::vector<Lane> ordered;
    for(auto &[key,lane]:result)ordered.push_back(std::move(lane));
    return ordered;
}

// Pattern capture orders are unique even when a controller was fanned out
// to several instruments. Reserve a disjoint range per independent lane.
inline std::uint64_t lastOrder(const Pattern &pattern){
    std::uint64_t last=0;
    for(const auto &n:pattern.notes){
        last=std::max({last,n.midiOrder,n.midiOffOrder});
        if(n.midiKeyRelease)last=std::max(last,n.midiKeyRelease->order);
    }
    for(const auto &c:pattern.midiControls)last=std::max(last,c.order);
    for(const auto &e:pattern.midiSysEx)last=std::max(last,e.order);
    return last;
}
inline void appendLane(Pattern &pattern,const Lane &lane,unsigned division,const std::string &target,
                       unsigned channel,std::uint64_t &last,bool foldInitialBend=true,const KeyTuning *tuning=nullptr){
    if(pattern.midiCaptureId.empty())pattern.midiCaptureId=newId();
    std::vector<std::uint64_t> orders;
    for(const auto *n:lane.notes){
        orders.push_back(n->order);
        if(n->offOrder)orders.push_back(n->offOrder);
    }
    for(const auto *c:lane.controls)orders.push_back(c->order);
    if(last+orders.size()>1000000)throw std::runtime_error("MIDI file has too many events.");
    std::ranges::sort(orders);
    const auto order=[&](std::uint64_t original){
        return last+1+std::uint64_t(std::ranges::lower_bound(orders,original)-orders.begin());
    };
    for(const auto *source:lane.notes){
        auto note=importedMidiNote(*source,division,target,foldInitialBend,tuning);
        note.midiChannel=channel;
        note.midiCaptureId=pattern.midiCaptureId;
        note.midiOrder=order(source->order);
        note.midiOrderAt=note.start;
        if(source->offOrder){
            const Beat end(std::int64_t(source->end),division);
            note.midiOffOrder=order(source->offOrder);
            note.midiOffOrderAt=end;
            note.midiKeyRelease=NoteKeyRelease{end,note.start,note.midiOffOrder,
                source->releaseVelocity,source->zeroVelocityNoteOn,end};
        }
        pattern.notes.push_back(std::move(note));
    }
    for(const auto *c:lane.controls){
        const Beat at(std::int64_t(c->at),division);
        pattern.midiControls.push_back({newId(),at,target,channel,c->number,c->value,false,
            c->program?MidiControlKind::ProgramChange:MidiControlKind::Controller,order(c->order),at});
    }
    last+=orders.size();
}
inline void sortEvents(Pattern &part){
    std::ranges::stable_sort(part.notes,{},[](const Note &n){return std::pair{n.start.value(),n.midiOrder};});
    std::ranges::stable_sort(part.midiControls,{},[](const MidiControlEvent &c){return c.at.value();});
}
} // namespace midi_import

namespace midi_import {
ImportedMidi readMidiClip(Reader reader);
}

inline ImportedMidi readMidiFile(const std::filesystem::path &path) {
    using namespace midi_import;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if(size < 14 || size > 16 * 1024 * 1024)throw std::runtime_error("Invalid MIDI file or file exceeds 16 MiB.");
    std::vector<Byte> bytes(static_cast<std::size_t>(size));
    if(!file.seekg(0).read(reinterpret_cast<char *>(bytes.data()), std::streamsize(bytes.size())))
        throw std::runtime_error("Could not read MIDI file.");
    Reader reader(bytes);
    if(Reader(bytes).tag("SMF2CLIP"))return readMidiClip(Reader(std::span<const Byte>(bytes).subspan(8)));
    if(!reader.tag("MThd"))throw std::runtime_error("Invalid MIDI file header.");
    Reader header(reader.take(reader.number(4)));
    const auto format = header.number(2), count = header.number(2), division = header.number(2);
    if(format > 1 || !count || count > 1024 || (format == 0 && count != 1) || !division || division >= 0x8000)
        throw std::runtime_error("MIDI import supports format 0 and 1 with beat-based ticks.");
    ImportedMidi midi;
    midi.division = division;
    midi.tracks.resize(count);
    std::size_t eventCount = 0;
    std::vector<PitchEvent> pitchEvents;
    for(std::size_t i=0;i<midi.tracks.size();++i) {
        if(!reader.tag("MTrk"))throw std::runtime_error("Missing MIDI track chunk.");
        readTrack(Reader(reader.take(reader.number(4))), midi, midi.tracks[i], eventCount,i,pitchEvents);
    }
    resolvePitch(midi,std::move(pitchEvents));
    return midi;
}
} // namespace cw

