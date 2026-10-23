// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/Export.h"
#include "engine/AudioEngine.h"
#include <algorithm>
#include <array>
#include <fstream>
#include <unordered_map>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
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
void exportMidi(const Document &d, const std::filesystem::path &path) {
    validate(d);
    if (std::filesystem::exists(path))
        throw std::runtime_error("Output exists; choose a new filename");
    constexpr double sr = 48000;
    auto plan = compilePlayback(d, sr);
    auto tick = [&](std::uint64_t frame) {
        return std::uint32_t(std::llround(plan.tempo.beatAt(double(frame) / sr) * 960));
    };
    struct Event {
        std::uint32_t tick;
        Bytes data;
    };
    std::vector<Event> meta;
    auto addTempo = [&](double beat, double bpm) {
        Bytes data{0xff, 0x51, 3};
        number(data, std::uint32_t(std::llround(60000000 / bpm)), 3);
        meta.push_back({std::uint32_t(std::llround(beat * 960)), std::move(data)});
    };
    addTempo(0, d.bpm);
    for(std::size_t i=0;i<d.tempo.size();++i){
        const auto &point=d.tempo[i];addTempo(point.at.value(),point.bpm);
        if(point.linearToNext && i+1<d.tempo.size()){
            const double end=d.tempo[i+1].at.value();
            const auto startTick=std::uint64_t(std::llround(point.at.value()*960)),endTick=std::uint64_t(std::llround(end*960));
            if(endTick-startTick>1000000 || meta.size()+endTick-startTick>1000000)throw std::runtime_error("MIDI tempo ramp exceeds event capacity");
            // SMF has step tempo only. Per-tick integral averages preserve elapsed time at tick boundaries.
            for(auto t=startTick;t<endTick;++t){
                const double a=double(t)/960,b=double(t+1)/960;
                const double seconds=plan.tempo.secondsAt(b)-plan.tempo.secondsAt(a);
                addTempo(a,60*(b-a)/seconds);
            }
        }
    }
    meta.push_back({0, {0xff, 0x58, 4, 4, 2, 24, 8}});
    for (auto &m : d.markers)
        if (m.type == "meter") {
            int exponent = 0;
            for (int v = m.denominator; v > 1; v /= 2)
                ++exponent;
            meta.push_back(
                {std::uint32_t(std::llround(m.at.value() * 960)),
                 {0xff, 0x58, 4, (unsigned char)m.numerator, (unsigned char)exponent, 24, 8}});
        }
    std::stable_sort(meta.begin(), meta.end(), [](auto &a, auto &b) { return a.tick < b.tick; });
    Bytes timing;
    std::uint32_t prior = 0;
    for (auto &e : meta) {
        varlen(timing, e.tick - prior);
        timing.insert(timing.end(), e.data.begin(), e.data.end());
        prior = e.tick;
    }
    timing.insert(timing.end(), {0, 0xff, 0x2f, 0});
    Bytes notes;
    for (int ch = 0; ch < 16; ++ch)
        if (ch != 9) {
            for (auto pair : {std::pair{101, 0}, std::pair{100, 0}, std::pair{6, 12},
                              std::pair{38, 0}, std::pair{101, 127}, std::pair{100, 127}})
                notes.insert(notes.end(), {0, (unsigned char)(0xb0 | ch), (unsigned char)pair.first,
                                           (unsigned char)pair.second});
        }
    struct Voice {
        int channel, key;
    };
    std::array<bool, 16> occupied{};
    occupied[9] = true;
    std::unordered_map<std::uint64_t, Voice> voices;
    prior = 0;
    for (auto &e : plan.events) {
        auto time = tick(e.frame);
        auto write = [&](Bytes message) {
            varlen(notes, time - prior);
            notes.insert(notes.end(), message.begin(), message.end());
            prior = time;
        };
        if(e.expression){if(auto found=voices.find(e.id);found!=voices.end()){const auto value=static_cast<unsigned char>(std::clamp(int(std::lround(e.expressionValue*127)),0,127));if(e.expression==1)write({static_cast<unsigned char>(0xd0|found->second.channel),value});else write({static_cast<unsigned char>(0xb0|found->second.channel),74,value});}}
        else if (e.pitch) {
            if (auto found = voices.find(e.id); found != voices.end()) {
                auto delta = 69 + 12 * std::log2(e.hz / 440) - found->second.key;
                if (std::abs(delta) > 12)
                    throw std::runtime_error("MIDI glide exceeds +/-12-semitone bend range");
                int bend = std::clamp(int(std::round(8192 + delta * 8192 / 12)), 0, 16383);
                write({(unsigned char)(0xe0 | found->second.channel), (unsigned char)(bend & 127),
                       (unsigned char)(bend >> 7)});
            }
        } else if (e.on) {
            int ch = 0;
            while (ch < 16 && occupied[ch])
                ++ch;
            if (ch == 16)
                throw std::runtime_error(
                    "Microtonal MIDI export exceeds 15 simultaneous voices; reduce polyphony");
            double midi = 69 + 12 * std::log2(e.hz / 440);
            int key = int(std::round(midi));
            if (key < 0 || key > 127)
                throw std::runtime_error(
                    "MIDI export note outside 0-127; original project preserved");
            int bend = std::clamp(int(std::round(8192 + (midi - key) * 8192 / 12)), 0, 16383);
            auto &instrument = d.channels[e.channel];
            write({(unsigned char)(0xb0 | ch), 0,
                   (unsigned char)std::clamp(instrument.bank / 128, 0, 127)});
            write({(unsigned char)(0xb0 | ch), 32, (unsigned char)(instrument.bank % 128)});
            write(
                {(unsigned char)(0xc0 | ch), (unsigned char)std::clamp(instrument.preset, 0, 127)});
            write({(unsigned char)(0xe0 | ch), (unsigned char)(bend & 127),
                   (unsigned char)(bend >> 7)});
            write({(unsigned char)(0x90 | ch), (unsigned char)key,
                   (unsigned char)std::clamp(int(std::round(e.velocity * 127)), 1, 127)});
            occupied[ch] = true;
            voices[e.id] = {ch, key};
        } else if (auto found = voices.find(e.id); found != voices.end()) {
            write({(unsigned char)(0x80 | found->second.channel), (unsigned char)found->second.key,
                   0});
            occupied[found->second.channel] = false;
            voices.erase(found);
        }
    }
    notes.insert(notes.end(), {0, 0xff, 0x2f, 0});
    Bytes file{'M', 'T', 'h', 'd'};
    number(file, 6, 4);
    number(file, 1, 2);
    number(file, 2, 2);
    number(file, 960, 2);
    for (auto *track : {&timing, &notes}) {
        file.insert(file.end(), {'M', 'T', 'r', 'k'});
        number(file, std::uint32_t(track->size()), 4);
        file.insert(file.end(), track->begin(), track->end());
    }
    auto temp = path;
    temp += L".tmp";
    if (std::filesystem::exists(temp))
        throw std::runtime_error("Temporary MIDI output exists; choose a new filename");
    std::ofstream stream(temp, std::ios::binary);
    stream.write(reinterpret_cast<const char *>(file.data()), file.size());
    stream.close();
    if (!stream)
        throw std::runtime_error("MIDI write failed");
    std::filesystem::rename(temp, path);
}
bool exportProject(const Document &d, const std::filesystem::path &root,
                   const std::filesystem::path &out, const std::atomic<bool> *cancel,
                   ExportOptions options) {
    if(options.masteringReport)*options.masteringReport={};
    auto extension = out.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    if (extension == ".mid" || extension == ".midi") {
        exportMidi(d, out);
        return false;
    }
    AudioMasteringReport masteringReport;
    auto render=[&](const std::filesystem::path &destination,WavEncoding encoding){
        if(std::filesystem::exists(destination))throw std::runtime_error("Output exists; choose a new filename");
        auto processing=options.mastering;
        // Lossy formats use float input; PCM bit depth/dither are WAV-only settings.
        if(extension!=".wav")processing.dither=ExportDither::None;
        validateMastering(processing,encoding);
        if(!processing.enabled())return exportWav(d,root,destination,options.sampleRate,cancel,options.tailSeconds,encoding,options.automaticTail,options.silenceThresholdDb,options.silenceWindowSeconds,options.mainThreadTasks,options.workerExecutable);
        auto source=destination;source+=L".unmastered.wav";
        if(std::filesystem::exists(source))throw std::runtime_error("Temporary mastering file exists; choose a new filename");
        struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}} cleanup{source};
        const auto tail=exportWav(d,root,source,options.sampleRate,cancel,options.tailSeconds,WavEncoding::Float32,options.automaticTail,options.silenceThresholdDb,options.silenceWindowSeconds,options.mainThreadTasks,options.workerExecutable);
        masteringReport=masterAudioFile(source,destination,encoding,processing,cancel);
        return tail;
    };
    if (extension == ".wav") {
        const auto tail=render(out,options.wavEncoding);
        if(options.masteringReport)*options.masteringReport=masteringReport;
        return tail;
    }
    if (extension != ".ogg" && extension != ".mp3")
        throw std::runtime_error("Choose WAV, OGG, MP3 or MIDI extension");
    if (std::filesystem::exists(out))
        throw std::runtime_error("Output exists; choose a new filename");
    wchar_t executable[32768]{};
    if (!SearchPathW(nullptr, L"ffmpeg.exe", nullptr, 32768, executable, nullptr))
        throw std::runtime_error("OGG/MP3 export requires FFmpeg on PATH");
    auto wav = out;
    wav += L".render.wav";
    auto encoded = out;
    encoded += L".encoded";
    encoded += out.extension().wstring();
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
    const bool tailLimitReached=render(wav,WavEncoding::Float32);
    std::wstring command =
        L"\"" + std::wstring(executable) + L"\" -nostdin -hide_banner -loglevel error -n -i \"" +
        wav.wstring() + L"\" " +
        (extension == ".ogg" ? std::wstring(L"-c:a libvorbis -q:a 5 ")
                             : L"-c:a libmp3lame -b:a 192k -ar " +
                                   std::to_wstring(std::min(options.sampleRate, 48000)) + L" ") +
        L"\"" + encoded.wstring() + L"\"";
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &info, &process))
        throw std::runtime_error("Cannot start FFmpeg encoder");
    bool cancelled = false;
    while (WaitForSingleObject(process.hProcess, 100) == WAIT_TIMEOUT)
        if (cancel && cancel->load()) {
            cancelled = true;
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            break;
        }
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    if (cancelled)
        throw std::runtime_error("Export cancelled");
    if (code || !std::filesystem::exists(encoded))
        throw std::runtime_error("FFmpeg export failed; check installed encoders");
    std::filesystem::rename(encoded, out);
    masteringReport.preLossyEncoding=true;
    if(options.masteringReport)*options.masteringReport=masteringReport;
    return tailLimitReached;
}
} // namespace cw
