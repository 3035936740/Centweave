// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Model.h"
#include <algorithm>
#include <array>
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
    };
    struct Control {Tick at; unsigned channel, number, value; bool program;};
    struct Bend {Tick at; unsigned channel; double cents; std::uint64_t order = 0;};
    struct Track {
        std::string name;
        std::vector<Note> notes;
        std::vector<Control> controls;
        std::vector<Bend> bends;
        std::string tuningText;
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
            if(type == 3 && track.name.empty()) {
                // Legacy MIDI names need not use UTF-8. Retain printable ASCII.
                for(const auto ch : data) {
                    if(track.name.size() == 120)break;
                    if(ch >= 32 && ch < 127)track.name.push_back(char(ch));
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
        if(kind == 9 && second)active[channel * 128 + first].push_back({tick, second,eventCount,port});
        else if(kind == 8 || kind == 9) {
            const auto found = active.find(channel * 128 + first);
            if(found == active.end())continue;
            const auto on = found->second.front();
            found->second.pop_front();
            if(found->second.empty())active.erase(found);
            if (tick == on.at) continue; // A completed zero-length note has no sounding interval.
            track.notes.push_back({on.at, tick, channel, first, on.velocity,on.order});
            track.notes.back().port=on.port;
        } else if(kind == 0xb || kind == 0xc) {
            track.controls.push_back({tick, channel, first, second, kind == 0xc});
            if(kind == 0xb)pitchEvents.push_back({tick,trackIndex,eventCount,kind,channel,first,second,port});
        } else if(kind == 0xe) {
            pitchEvents.push_back({tick,trackIndex,eventCount,kind,channel,first,second,port});
        }
    }
    for(const auto &[key, onsets] : active) for(const auto &on : onsets) {
        track.notes.push_back({on.at, std::max(tick, on.at + 1), key / 128, key % 128, on.velocity,on.order});
        track.notes.back().port=on.port;
    }
}

inline void resolvePitch(ImportedMidi &midi, std::vector<PitchEvent> events) {
    using Position = std::pair<ImportedMidi::Tick,std::uint64_t>;
    std::ranges::stable_sort(events,{},[](const auto &e){return Position{e.at,e.order};});
    struct State {
        unsigned rpnMsb=127,rpnLsb=127,semitones=2,cents=0,value=8192;
        double offset=0;
    };
    using Address=std::pair<unsigned,unsigned>; // A MIDI port owns its sixteen channel bend states.
    std::map<Address,State> states;
    std::map<Address,std::vector<ImportedMidi::Bend>> lanes;
    for (const auto &e : events) {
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
} // namespace midi_import

// Materialize the sounding onset and preserve subsequent channel bends as per-note steps.
inline Note importedMidiNote(const ImportedMidi::Note &source, unsigned division, const std::string &channel) {
    Note note;
    note.id=newId();
    note.channelId=channel;
    note.start=Beat(std::int64_t(source.start),division);
    note.duration=Beat(std::int64_t(source.end-source.start),division);
    note.pitch=Pitch::relative((int(source.key)-69)*100.+source.cents);
    note.velocity=source.velocity/127.;
    note.midiChannel=source.channel;
    if (!source.pitch.empty()) {
        if (source.pitch.front().at) note.pitchCurve.push_back({Beat{},0.,true});
        for (const auto &point : source.pitch)
            note.pitchCurve.push_back({Beat(std::int64_t(point.at),division),point.cents,true});
    }
    return note;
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

