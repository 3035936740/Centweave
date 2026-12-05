// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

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
    struct Note {Tick start, end; unsigned channel, key, velocity;};
    struct Control {Tick at; unsigned channel, number, value; bool program;};
    struct Bend {Tick at; unsigned channel; double cents;};
    struct Track {
        std::string name;
        std::vector<Note> notes;
        std::vector<Control> controls;
        std::vector<Bend> bends;
    };
    struct Meter {int numerator, denominator;};
    unsigned division = 0;
    std::vector<Track> tracks;
    std::map<Tick, double> tempo;
    std::map<Tick, Meter> meters;
};

namespace midi_import {
using Byte = std::uint8_t;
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

inline void readTrack(Reader reader, ImportedMidi &midi, ImportedMidi::Track &track, std::size_t &eventCount) {
    using Tick = ImportedMidi::Tick;
    struct Onset {Tick at; unsigned velocity;};
    std::map<unsigned, std::deque<Onset>> active;
    struct BendState {unsigned rpnMsb = 127, rpnLsb = 127, semitones = 2, cents = 0, value = 8192;};
    std::array<BendState,16> bends;
    unsigned running = 0;
    Tick tick = 0;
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
            if(type == 0x51 && data.size() == 3) {
                const auto period = (unsigned(data[0]) << 16) | (unsigned(data[1]) << 8) | data[2];
                if(!period)throw std::runtime_error("Invalid MIDI tempo.");
                midi.tempo[tick] = 60000000. / period;
            }
            if(type == 0x58 && data.size() == 4 && data[0] > 0 && data[0] <= 32 && data[1] <= 6)
                midi.meters[tick] = {data[0], 1 << data[1]};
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
        if(kind == 9 && second)active[channel * 128 + first].push_back({tick, second});
        else if(kind == 8 || kind == 9) {
            const auto found = active.find(channel * 128 + first);
            if(found == active.end())continue;
            const auto on = found->second.front();
            found->second.pop_front();
            if(found->second.empty())active.erase(found);
            track.notes.push_back({on.at, std::max(tick, on.at + 1), channel, first, on.velocity});
        } else if(kind == 0xb || kind == 0xc) {
            track.controls.push_back({tick, channel, first, second, kind == 0xc});
            if(kind == 0xb) {
                auto &bend = bends[channel];
                const auto previousRange = 100 * bend.semitones + bend.cents;
                if(first == 101)bend.rpnMsb = second;
                else if(first == 100)bend.rpnLsb = second;
                else if(first == 98 || first == 99)bend.rpnMsb = bend.rpnLsb = 127;
                else if(bend.rpnMsb == 0 && bend.rpnLsb == 0) {
                    if(first == 6)bend.semitones = second;
                    if(first == 38)bend.cents = second < 100 ? second : 99;
                }
                const auto range = 100 * bend.semitones + bend.cents;
                if(range != previousRange && bend.value != 8192)
                    track.bends.push_back({tick, channel, (int(bend.value) - 8192) * (double(range) / 8192)});
            }
        } else if(kind == 0xe) {
            auto &bend = bends[channel];
            bend.value = first | (second << 7);
            track.bends.push_back({tick, channel, (int(bend.value) - 8192) * ((100. * bend.semitones + bend.cents) / 8192)});
        }
    }
    for(const auto &[key, onsets] : active)
        for(const auto &on : onsets)track.notes.push_back({on.at, std::max(tick, on.at + 1), key / 128, key % 128, on.velocity});
}
} // namespace midi_import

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
    for(auto &track : midi.tracks) {
        if(!reader.tag("MTrk"))throw std::runtime_error("Missing MIDI track chunk.");
        readTrack(Reader(reader.take(reader.number(4))), midi, track, eventCount);
    }
    return midi;
}
} // namespace cw

