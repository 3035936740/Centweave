// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Entry point: command-line probes, then the SDL window that hosts the
// CPU-raster interface with reusable SDL texture/surface presentation.
#include "../../tests/RecordingCrashFixture.h"
#include "core/Paths.h"
#include "core/LanguagePack.h"
#include "engine/AudioEngine.h"
#include "gui/Png.h"
#include "gui/ParallelRenderer.h"
#include "gui/Viewport.h"
#include "app/MainWindowChrome.h"
#include "app/WindowPresentation.h"
#include "app/WindowFileDrops.h"
#include "app/WindowTextInput.h"
#include "app/PluginRestartWake.h"
#include "app/PluginPitchProbe.h"
#include "app/AutoPluginPitch.h"
#include "core/PluginFormat.h"
#include "plugins/PluginHost.h"
#include "plugins/HostPitch.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/PluginWorker.h"
#include "plugins/RemoteInstrument.h"
#include "platform/Process.h"
#include "project/ProjectIO.h"
#include "ui/AppShell.h"
#include <SDL3/SDL.h>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#include <shellapi.h>
#include "platform/windows/WindowOwner.h"
#include "platform/windows/ModalWindows.h"
#include "platform/windows/WinMidiShortInput.h"
#include "platform/windows/WinMidiMpeEvidence.h"
#endif
namespace cw {
int runPresentationProbe(const std::filesystem::path &output);
int runUiScreenshots(const std::filesystem::path &base, const std::filesystem::path &output, Language language, bool light);
int runUiTest(const std::filesystem::path &base, const std::filesystem::path &output, Language language, bool light, std::string_view test,const std::filesystem::path &fixture,bool texturePresent);
}
namespace {
using cw::gui::Key;
unsigned midiProbeArgument(std::string_view text,const char *error){
    unsigned value=0;
    const auto end=text.data()+text.size();
    const auto parsed=std::from_chars(text.data(),end,value);
    if(parsed.ec!=std::errc{} || parsed.ptr!=end)throw std::invalid_argument(error);
    return value;
}
#ifdef _WIN32
struct MidiAuditionCapture final : cw::AudioCallbackObserver {
    static constexpr float threshold=1e-5f;
    MidiAuditionCapture(cw::AudioEngine &target,unsigned listenMs):
        engine(target),listenNs(std::uint64_t(listenMs)*1000000){}

    cw::AudioEngine &engine;
    const std::uint64_t listenNs;
    std::atomic<std::uint64_t> armedAt{0};
    std::atomic<bool> quiet{false},unrelatedOutput{false},noteSubmitted{false},releaseSubmitted{false},onsetReady{false};
    // MIDI sink fields are read only after detaching the sink.
    cw::MidiStampedMessage noteOn{},noteOff{};
    unsigned repeatedNoteOns=0,shortMessages=0,positiveNoteOns=0,outsideWindow=0;
    // Audio observer fields are read only after stopping the device.
    cw::PreviewClockBlock clock{};
    std::uint64_t callbackNs=0,streamFrame=0;
    std::uint64_t onsetFrame=0,onsetTimelineNs=0,onsetCallbackNs=0,bufferReadyNs=0;
    unsigned onsetCallbackOffset=0,onsetCallbackFrames=0;
    float onsetLevel=0;

    static std::uint64_t now() noexcept {
        return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    static bool receive(void *target,const cw::MidiStampedMessage &message) noexcept {
        auto &self=*static_cast<MidiAuditionCapture *>(target);
        if(!message.packed && !message.timestampNs)return self.engine.enqueueMidiInput(message);
        const auto arm=self.armedAt.load(std::memory_order_acquire);
        const auto ingress=message.receivedAtNs;
        ++self.shortMessages;
        const auto note=cw::decodeMidi(message.packed);
        if(note && (note->status&0xf0)==0x90 && note->value)++self.positiveNoteOns;
        if(!cw::winMidiAuditionInputWithinWindow(message,arm,self.listenNs)){
            ++self.outsideWindow;
            return true;
        }
        if(!note)return true;
        const auto status=note->status&0xf0;
        // A matching release shares the key and channel; release velocity
        // and the choice of Note Off versus zero-velocity Note On may differ.
        const bool sameKey=(message.packed&0x7f0f)==(self.noteOn.packed&0x7f0f);
        if(status==0x90 && note->value){
            if(!self.noteOn.timestampNs){
                self.noteOn=message;
                self.noteSubmitted.store(true,std::memory_order_release);
                return self.engine.enqueueMidiInput(message);
            }
            if(sameKey)++self.repeatedNoteOns;
        }else if((status==0x80 || status==0x90) && self.noteOn.timestampNs && !self.noteOff.timestampNs &&
                 sameKey && ingress>=self.noteOn.receivedAtNs){
            self.noteOff=message;
            const auto accepted=self.engine.enqueueMidiInput(message);
            self.releaseSubmitted.store(accepted,std::memory_order_release);
            return accepted;
        }
        return true;
    }
    void enter() noexcept override {callbackNs=0;}
    void previewClock(const cw::PreviewClockBlock &next,std::uint64_t measuredNs) noexcept override {
        clock=next;callbackNs=measuredNs;
    }
    void leave(float *stereo,std::uint32_t frames) noexcept override {
        if(!callbackNs || onsetReady.load(std::memory_order_relaxed))return;
        const auto ready=now();
        for(unsigned offset=0;offset<frames;++offset){
            const auto level=(std::max)(std::abs(stereo[2*offset]),std::abs(stereo[2*offset+1]));
            if(!std::isfinite(level) || !(level>=threshold))continue;
            if(!noteSubmitted.load(std::memory_order_acquire)){
                unrelatedOutput.store(true,std::memory_order_release);
                return;
            }
            onsetFrame=streamFrame+offset;
            onsetTimelineNs=clock.advanced(offset).ns;
            onsetCallbackNs=callbackNs;
            onsetCallbackOffset=offset;
            onsetCallbackFrames=frames;
            bufferReadyNs=ready;
            onsetLevel=level;
            onsetReady.store(true,std::memory_order_release);
            return;
        }
        streamFrame+=frames;
        quiet.store(true,std::memory_order_release);
    }
};
cw::MidiDevice midiProbeInputPort(unsigned inputId) {
    const auto ports=cw::MidiInputPort::devices();
    const auto port=std::find_if(ports.begin(),ports.end(),[&](const auto &device){return device.id==inputId;});
    if(port==ports.end())throw std::invalid_argument("Selected MIDI input port is unavailable");
    return *port;
}

void measureMidiAudition(const std::filesystem::path &base,unsigned inputId,unsigned duration,
                         const cw::AudioDeviceSettings &settings,nlohmann::json &report) {
    const auto port=midiProbeInputPort(inputId);
    report["input"]={{"id",port.id},{"name",port.name},{"deviceInterface",port.deviceInterface}};
    auto engine=std::make_unique<cw::AudioEngine>();
    MidiAuditionCapture capture(*engine,duration);
    cw::MiniaudioBackend device(*engine,settings);
    cw::MidiInputPort input(port,true);
    engine->prepare(cw::Document{},base,device.sampleRate());
    engine->setAuditionOnly(true);
    std::array<double,128> pitches{};
    for(unsigned key=0;key<pitches.size();++key)pitches[key]=cw::standardHz(key);
    const auto lead=cw::midiInputLeadFrames(device.period(),device.nativeSampleRate(),device.sampleRate());
    engine->configureMidiInput(0,pitches,cw::MidiPerformance{},lead);
    report["output"]={{"name",device.name()},{"endpointId",device.outputEndpoint()},
        {"sampleRate",device.sampleRate()},{"nativeSampleRate",device.nativeSampleRate()},
        {"nativePeriodFrames",device.period()},{"engineMidiLeadFrames",lead},
        {"onsetThresholdLinear",MidiAuditionCapture::threshold}};
    device.attachObserver(&capture);
    input.setAudioSink(MidiAuditionCapture::receive,&capture);
    device.start();
    const auto baselineDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    while(!capture.quiet.load(std::memory_order_acquire) && !capture.unrelatedOutput.load(std::memory_order_acquire) &&
          std::chrono::steady_clock::now()<baselineDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if(capture.quiet.load(std::memory_order_acquire) && !capture.unrelatedOutput.load(std::memory_order_acquire)){
        const auto arm=MidiAuditionCapture::now();
        capture.armedAt.store(arm,std::memory_order_release);
        std::cerr<<"Play and release one MIDI note. Waiting up to "<<duration<<" ms.\n"<<std::flush;
        do{
            for(unsigned i=0;i<256 && input.popStamped();++i){}
            if(capture.onsetReady.load(std::memory_order_acquire) &&
               capture.releaseSubmitted.load(std::memory_order_acquire) && engine->midiInputTiming().dispatched==2)break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }while(!capture.unrelatedOutput.load(std::memory_order_acquire) &&
                 MidiAuditionCapture::now()-arm<capture.listenNs);
    }
    input.setAudioSink(nullptr,nullptr);
    input.stopReceiving();
    // A note admitted before the input cutoff may still be queued for the
    // next WASAPI buffer. Give its diagnostics a bounded tail after detaching.
    if(capture.noteOn.timestampNs){
        const auto ready=[&]{
            return capture.onsetReady.load(std::memory_order_acquire) &&
                (!capture.noteOff.timestampNs || engine->midiInputTiming().dispatched==2);
        };
        const auto diagnosticsDeadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
        while(!ready() && device.running() && !capture.unrelatedOutput.load(std::memory_order_acquire) &&
              std::chrono::steady_clock::now()<diagnosticsDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool stopped=device.stop();
    const auto events=device.deviceEvents();
    report["deviceNotifications"]={{"started",events.started},{"stopped",events.stopped},
        {"unexpectedStops",events.unexpectedStops},{"rerouted",events.rerouted},
        {"interruptionBegan",events.interruptionBegan},{"interruptionEnded",events.interruptionEnded},
        {"unlocked",events.unlocked},{"disrupted",events.streamDisrupted()}};
    if(!stopped)throw std::runtime_error("WASAPI stop failed");
    const auto timing=engine->midiInputTiming();
    report["engine"]={{"received",timing.received},{"dispatched",timing.dispatched},{"late",timing.late},
                      {"maxLatenessNs",timing.maxLatenessNs},{"rejectedNotes",timing.rejectedNotes}};
    const auto describe=[](const cw::MidiStampedMessage &message){
        return nlohmann::json{{"channel",1+(message.packed&0xf)},{"note",(message.packed>>8)&0x7f},
            {"velocity",(message.packed>>16)&0x7f},{"driverMillis",message.driverMillis},
            {"driverTimestampNs",message.timestampNs},{"winmmIngressNs",message.receivedAtNs},{"inputOrder",message.inputOrder}};
    };
    const auto armedAt=capture.armedAt.load(std::memory_order_acquire);
    if(armedAt)report["inputWindow"]={{"startNs",armedAt},{"durationMs",duration}};
    report["ignoredRepeatedNoteOns"]=capture.repeatedNoteOns;
    report["winmmObserved"]={{"shortMessages",capture.shortMessages},{"positiveNoteOns",capture.positiveNoteOns},
                              {"outsideWindow",capture.outsideWindow}};
    if(capture.noteOn.timestampNs)report["noteOn"]=describe(capture.noteOn);
    if(capture.noteOff.timestampNs)report["noteOff"]=describe(capture.noteOff);
    if(capture.onsetReady.load(std::memory_order_acquire)){
        const auto deltaMs=[](std::uint64_t after,std::uint64_t before){
            return (after>=before?double(after-before):-double(before-after))/1e6;
        };
        report["preDacOnset"]={{"streamFrame",capture.onsetFrame},{"callbackOffsetFrames",capture.onsetCallbackOffset},
            {"callbackFrames",capture.onsetCallbackFrames},{"levelLinear",capture.onsetLevel},
            {"callbackStartNs",capture.onsetCallbackNs},{"bufferReadyNs",capture.bufferReadyNs},
            {"engineTimelineEstimateNs",capture.onsetTimelineNs},
            {"winmmIngressToBufferReadyMs",deltaMs(capture.bufferReadyNs,capture.noteOn.receivedAtNs)},
            {"driverTimestampToBufferReadyMs",deltaMs(capture.bufferReadyNs,capture.noteOn.timestampNs)},
            {"driverTimestampToEngineTimelineEstimateMs",deltaMs(capture.onsetTimelineNs,capture.noteOn.timestampNs)}};
    }
    if(events.streamDisrupted())throw std::runtime_error("The WASAPI stream was interrupted during MIDI audition");
    if(input.takeFailure() || engine->takeMidiInputFailure())throw std::runtime_error("The MIDI input reported a driver or queue error");
    if(capture.unrelatedOutput.load(std::memory_order_acquire))throw std::runtime_error("The WASAPI stream was not silent before the note");
    if(!armedAt)throw std::runtime_error("No silent WASAPI callback was available to arm the probe");
    if(!capture.noteOn.timestampNs)throw std::runtime_error("No fresh positive-velocity WinMM Note On arrived before timeout");
    if(!capture.onsetReady.load(std::memory_order_acquire))throw std::runtime_error("The note did not produce a pre-DAC onset");
    if(capture.bufferReadyNs<capture.noteOn.receivedAtNs)throw std::runtime_error("The observed PCM preceded MIDI ingress");
    if(timing.rejectedNotes)throw std::runtime_error("The audition engine rejected the note");
    if(!capture.noteOff.timestampNs)throw std::runtime_error("No matching Note Off arrived before timeout");
    if(timing.received!=2 || timing.dispatched!=2)
        throw std::runtime_error("The audition engine did not dispatch the matching note pair");
    report["ok"]=true;
}

void measureMpeInput(unsigned inputId,bool upper,unsigned members,unsigned duration,nlohmann::json &report) {
    if(members<2 || members>15)throw std::invalid_argument("MPE member count must be 2-15");
    if(!duration || duration>120000)throw std::invalid_argument("MPE listen duration must be 1-120000 ms");

    const auto port=midiProbeInputPort(inputId);
    report["input"]={{"id",port.id},{"name",port.name},{"deviceInterface",port.deviceInterface}};
    const unsigned managerChannel=upper?15:0;
    cw::MpeInputZones zones;
    zones.configure(managerChannel,members);
    report["zone"]={{"direction",upper?"upper":"lower"},{"managerChannel",managerChannel+1},{"members",members}};
    constexpr std::size_t capacity=65536;
    std::vector<cw::MidiStampedMessage> messages;
    messages.reserve(capacity);
    cw::MidiInputPort input(port,true);
    const auto armedAt=MidiAuditionCapture::now();
    const auto listenNs=std::uint64_t(duration)*1000000;
    report["listenMs"]=duration;
    std::cerr<<"Hold two notes and exercise pitch bend, pressure and CC74 on each, then release both.\n"
             <<"Listening for "<<duration<<" ms on the selected MIDI input.\n"<<std::flush;
    bool overflow=false;
    const auto drain=[&]{
        for(unsigned count=0;count<cw::MidiMessageQueue::maxPending;++count){
            const auto event=input.popStamped();
            if(!event)break;
            if(!cw::winMidiAuditionInputWithinWindow(*event,armedAt,listenNs) || !cw::decodeMidi(event->packed))continue;
            if(messages.size()==capacity){overflow=true;continue;}
            messages.push_back(*event);
        }
    };
    while(!overflow && MidiAuditionCapture::now()-armedAt<listenNs){
        drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    input.stopReceiving();
    drain();

    using json=nlohmann::json;
    const auto evidence=cw::inspectWinMidiMpeInput(messages,zones,managerChannel);
    auto trace=json::array();
    for(const auto &event:messages){
        const auto message=*cw::decodeMidi(event.packed);
        trace.push_back({{"offsetNs",event.receivedAtNs-armedAt},{"driverMillis",event.driverMillis},
                         {"inputOrder",event.inputOrder},{"status",message.status},
                         {"data1",message.key},{"data2",message.value}});
    }
    auto memberReport=json::array();
    unsigned paired=0;
    for(unsigned channel=0;channel<evidence.members.size();++channel){
        if(!(evidence.overlap&(1u<<channel)))continue;
        const auto &member=evidence.members[channel];
        if(member.starts && member.starts==member.releases)++paired;
        memberReport.push_back({{"channel",channel+1},{"noteOns",member.starts},{"matchingReleases",member.releases},
                                {"distinctPitchBend",member.expressions[cw::MpePitch]},
                                {"distinctPressure",member.expressions[cw::MpePressure]},
                                {"distinctCc74",member.expressions[cw::MpeBrightness]}});
    }
    report["overlappingMembers"]=std::move(memberReport);
    report["pairedOverlappingMemberChannels"]=paired;
    report["memberNoteCollisions"]=evidence.collisions;
    report["minimumPeerStabilityMs"]=cw::WinMidiMpeEvidence::minimumPeerStabilityMs;
    report["peerStabilityClock"]="WinMM driver milliseconds";
    report["traceLimitExceeded"]=overflow;
    report["events"]=std::move(trace);
    if(input.takeFailure())throw std::runtime_error("The MIDI input reported a driver or queue error");
    if(overflow)throw std::runtime_error("The MIDI input trace exceeded its bounded capacity");
    if(evidence.collisions || evidence.held || paired<2)
        throw std::runtime_error("Expected two overlapping member notes with matching physical releases");
    const auto pair=evidence.independentPair();
    if(!pair)throw std::runtime_error("Expected independent pitch bend, pressure and CC74 on the same pair of held member channels");
    report["independentMemberChannels"]={(*pair)[0]+1,(*pair)[1]+1};
    report["ok"]=true;
}

#endif
Key translateKey(SDL_Keycode key) {
    if(key >= SDLK_A && key <= SDLK_Z)return Key(int(Key::A) + int(key - SDLK_A));
    if(key >= SDLK_0 && key <= SDLK_9)return Key(int(Key::Num0) + int(key - SDLK_0));
    if(key >= SDLK_F1 && key <= SDLK_F12)return Key(int(Key::F1) + int(key - SDLK_F1));
    switch(key) {
    case SDLK_RETURN: case SDLK_KP_ENTER: return Key::Enter;
    case SDLK_ESCAPE: return Key::Escape;
    case SDLK_TAB: return Key::Tab;
    case SDLK_BACKSPACE: return Key::Backspace;
    case SDLK_DELETE: return Key::Delete;
    case SDLK_INSERT: return Key::Insert;
    case SDLK_LEFT: return Key::Left;
    case SDLK_RIGHT: return Key::Right;
    case SDLK_UP: return Key::Up;
    case SDLK_DOWN: return Key::Down;
    case SDLK_HOME: return Key::Home;
    case SDLK_END: return Key::End;
    case SDLK_PAGEUP: return Key::PageUp;
    case SDLK_PAGEDOWN: return Key::PageDown;
    case SDLK_SPACE: return Key::Space;
    case SDLK_PLUS: case SDLK_EQUALS: case SDLK_KP_PLUS: return Key::Plus;
    case SDLK_MINUS: case SDLK_KP_MINUS: return Key::Minus;
    default: return Key::None;
    }
}
unsigned translateMods(SDL_Keymod mods) {
    unsigned result = 0;
    if(mods & SDL_KMOD_SHIFT)result |= cw::gui::ModShift;
    if(mods & SDL_KMOD_RSHIFT)result |= cw::gui::ModRightShift;
    if(mods & SDL_KMOD_CTRL)result |= cw::gui::ModCtrl;
    if(mods & SDL_KMOD_ALT)result |= cw::gui::ModAlt;
    if(mods & SDL_KMOD_RALT)result |= cw::gui::ModRightAlt;
    if(mods & SDL_KMOD_GUI)result |= cw::gui::ModSuper;
    return result;
}
SDL_Cursor *createGrabCursor() {
    // Closed hand for canvas panning. '#' is the outline, 'o' is the fill.
    constexpr int size = 16;
    constexpr char shape[size][size + 1] = {
        "................",
        "................",
        "......##........",
        ".....#oo#.......",
        "...###oo###.....",
        "..#oo#oo#oo##...",
        "..#oo#oo#oo#o#..",
        "..#oooooooo#o#..",
        "...#ooooooooo#..",
        ".##oooooooooo#..",
        "#oo#ooooooooo#..",
        ".#oooooooooo#...",
        "..#oooooooo#....",
        "...#ooooooo#....",
        "....#######.....",
        "................",
    };
    std::array<Uint8, size * size / 8> data{}, mask{};
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int byte = (y * size + x) / 8;
            const auto bit = Uint8(0x80 >> (x % 8));
            if (shape[y][x] != '.') mask[byte] |= bit;
            if (shape[y][x] == '#') data[byte] |= bit;
        }
    }
    return SDL_CreateCursor(data.data(), mask.data(), size, size, 7, 8);
}
SDL_SystemCursor systemCursor(cw::gui::Cursor cursor) {
    using cw::gui::Cursor;
    switch(cursor) {
    case Cursor::Hand: return SDL_SYSTEM_CURSOR_POINTER;
    case Cursor::Text: return SDL_SYSTEM_CURSOR_TEXT;
    case Cursor::ResizeH: return SDL_SYSTEM_CURSOR_EW_RESIZE;
    case Cursor::ResizeV: return SDL_SYSTEM_CURSOR_NS_RESIZE;
    case Cursor::ResizeDiagonal: return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
    case Cursor::ResizeDiagonalReverse: return SDL_SYSTEM_CURSOR_NESW_RESIZE;
    case Cursor::Move: return SDL_SYSTEM_CURSOR_MOVE;
    case Cursor::Crosshair: return SDL_SYSTEM_CURSOR_CROSSHAIR;
    case Cursor::NotAllowed: return SDL_SYSTEM_CURSOR_NOT_ALLOWED;
    default: return SDL_SYSTEM_CURSOR_DEFAULT;
    }
}
} // namespace
int runApp(int argc, char **argv) {
    try {
        // A launch through PATH or a shortcut need not include the install directory in argv[0].
        const auto executable=cw::currentExecutable();
        const auto base=(executable.empty()?std::filesystem::absolute(cw::pathFromUtf8(argv[0])):executable).parent_path();
#ifdef _WIN32
        if(argc>1 && std::strcmp(argv[1],"--mpe-input-measure")==0){
            if(argc<6 || argc>7)
                throw std::invalid_argument("Usage: --mpe-input-measure input-id lower|upper members report.json [listen-ms]");
            nlohmann::json report={{"ok",false},{"scope","Physical WinMM input member expression"},
                {"audioRendered",false},{"driverTimestampResolutionMs",1}};
            try{
                const std::string_view zone=argv[3];
                if(zone!="lower" && zone!="upper")throw std::invalid_argument("MPE zone must be lower or upper");
                measureMpeInput(midiProbeArgument(argv[2],"Invalid MIDI input port ID"),zone=="upper",
                                midiProbeArgument(argv[4],"Invalid MPE member count"),
                                argc==7?midiProbeArgument(argv[6],"Invalid MPE listen duration"):30000,report);
            }catch(const cw::WinMidiPortError &e){
                report["error"]=e.what();
                report["winmm"]={{"operation",e.operation},{"portId",e.portId},{"result",e.result}};
            }catch(const std::exception &e){report["error"]=e.what();}
            std::ofstream file(cw::pathFromUtf8(argv[5]));
            if(!file)throw std::runtime_error("Cannot write MPE input report");
            file<<report.dump(2)<<'\n';
            file.close();
            if(!file)throw std::runtime_error("Cannot finish MPE input report");
            return report["ok"].get<bool>()?0:1;
        }

        if(argc>1 && std::strcmp(argv[1],"--midi-audition-measure")==0){
            if(argc<4)throw std::invalid_argument("Usage: --midi-audition-measure input-id report.json [listen-ms] [--sample-rate Hz] [--buffer frames] [--output-endpoint id]");
            nlohmann::json report={{"ok",false},{"scope","WinMM input to pre-DAC WASAPI render buffer"},
                {"driverTimestampResolutionMs",1},{"analogOutputMeasured",false}};
            try{
                const auto input=midiProbeArgument(argv[2],"Invalid MIDI input port ID");
                int i=4;
                unsigned duration=15000;
                if(i<argc && !std::string_view(argv[i]).starts_with("--"))
                    duration=midiProbeArgument(argv[i++],"Invalid MIDI listen duration");
                if(!duration || duration>120000)throw std::invalid_argument("MIDI listen duration must be 1-120000 ms");
                cw::AudioDeviceSettings settings;
                while(i<argc){
                    const std::string_view option=argv[i++];
                    if(option!="--sample-rate" && option!="--buffer" && option!="--output-endpoint")
                        throw std::invalid_argument("Unknown MIDI audition option: "+std::string(option));
                    if(i==argc || std::string_view(argv[i]).starts_with("--"))
                        throw std::invalid_argument("Missing value for MIDI audition option: "+std::string(option));
                    const std::string_view value=argv[i++];
                    if(option=="--sample-rate")settings.sampleRate=midiProbeArgument(value,"Invalid MIDI audition sample rate");
                    else if(option=="--buffer")settings.bufferFrames=midiProbeArgument(value,"Invalid MIDI audition buffer");
                    else settings.outputId=value;
                }
                if(settings.sampleRate<8000 || settings.sampleRate>384000 ||
                   settings.bufferFrames<32 || settings.bufferFrames>8192)
                    throw std::invalid_argument("MIDI audition requires 8000-384000 Hz and a buffer of 32-8192 frames");
                report["requestedOutput"]={{"endpointId",settings.outputId},{"sampleRate",settings.sampleRate},
                                           {"bufferFrames",settings.bufferFrames}};
                report["listenMs"]=duration;
                measureMidiAudition(base,input,duration,settings,report);
            }catch(const cw::WinMidiPortError &e){
                report["error"]=e.what();
                report["winmm"]={{"operation",e.operation},{"portId",e.portId},{"result",e.result}};
            }catch(const std::exception &e){report["error"]=e.what();}
            std::ofstream file(cw::pathFromUtf8(argv[3]));
            if(!file)throw std::runtime_error("Cannot write MIDI audition report");
            file<<report.dump(2);file.close();
            if(!file)throw std::runtime_error("Cannot finish MIDI audition report");
            std::cout<<report.dump(2)<<'\n';return report["ok"].get<bool>()?0:1;
        }
        if(argc>1 && (std::strcmp(argv[1],"--midi-loopback-measure")==0 || std::strcmp(argv[1],"--midi-sysex-loopback")==0)){
            const bool sysEx=std::strcmp(argv[1],"--midi-sysex-loopback")==0;
            if(argc!=5)throw std::runtime_error(std::string("Usage: ")+argv[1]+" input-id output-id report.json");
            nlohmann::json report={{"ok",false},{"scope",sysEx?
                "WinMM SysEx payload integrity over selected output and input":
                "Physical MIDI round trip including output/driver/cable; not one-way input or audio latency"}};
            if(!sysEx)report["driverTimestampResolutionMs"]=1;
            try{
                const auto inputId=midiProbeArgument(argv[2],"Invalid MIDI input port ID");
                const auto outputId=midiProbeArgument(argv[3],"Invalid MIDI output port ID");
                const auto inputs=cw::MidiInputPort::devices(),outputs=cw::midiLoopbackOutputs();
                const auto input=std::find_if(inputs.begin(),inputs.end(),[&](const auto &p){return p.id==inputId;});
                const auto output=std::find_if(outputs.begin(),outputs.end(),[&](const auto &p){return p.id==outputId;});
                if(input==inputs.end() || output==outputs.end())throw std::runtime_error("Selected MIDI loopback ports are unavailable");
                report["input"]={{"id",inputId},{"name",input->name}};
                report["output"]={{"id",outputId},{"name",output->name}};
                if(sysEx){
                    auto &packets=report["packets"]=nlohmann::json::array();
                    for(const auto &sample:cw::measureMidiSysExLoopback(*input,*output))
                        packets.push_back({{"bytes",sample.bytes},{"completionMs",sample.completionMs}});
                }else{
                    const auto timing=cw::measureMidiLoopback(*input,*output);
                    report["medianMs"]=timing.medianMs;report["spreadMs"]=timing.spreadMs;
                    report["samplesMs"]=timing.samplesMs;report["sampleCount"]=timing.samplesMs.size();
                }
                report["ok"]=true;
            }catch(const cw::WinMidiPortError &e){
                report["error"]=e.what();
                report["winmm"]={{"operation",e.operation},{"portId",e.portId},{"result",e.result}};
            }catch(const std::exception &e){report["error"]=e.what();}
            std::ofstream file(cw::pathFromUtf8(argv[4]));
            if(!file)throw std::runtime_error("Cannot write MIDI loopback report");
            file<<report.dump(2);file.close();
            if(!file)throw std::runtime_error("Cannot finish MIDI loopback report");
            std::cout<<report.dump(2)<<'\n';return report["ok"].get<bool>()?0:1;
        }
#endif
        if(argc>2 && std::strcmp(argv[1],"--presentation-probe")==0)return cw::runPresentationProbe(cw::pathFromUtf8(argv[2]));
        if(argc>2 && std::strcmp(argv[1],"--recording-crash-fixture")==0)return cw::recordingCrashFixture(cw::pathFromUtf8(argv[2]));
        if(argc==6 && std::strcmp(argv[1],"--auto-plugin-pitch")==0)
            return cw::pitchTest::automaticPitchChild(cw::pathFromUtf8(argv[2]),argv[3],std::stoull(argv[4]),std::stoi(argv[5]));
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker")==0)return cw::runPluginWorker(cw::pathFromUtf8(argv[2]));
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-main-stall-probe")==0){cw::probePluginWorkerMainStall(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-timeout-probe")==0){cw::probePluginWorkerTimeout(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-parent-wait")==0)return cw::runPluginWorkerParentWait(cw::pathFromUtf8(argv[2]));
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-orphan-probe")==0){cw::probePluginWorkerOrphan(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-state-probe")==0){cw::probePluginWorkerRoundTrip(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]),argc>3 && std::strcmp(argv[3],"--exact")==0,argc>4?std::stoi(argv[4]):69);return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-offline-probe")==0){cw::probeRemoteOffline(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]),std::none_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--without-automation")==0;}));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-expression-burst-probe")==0){cw::probePluginWorkerExpressionBurst(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-expression-state-probe")==0){cw::probeRemoteExpressionState(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-editor-probe")==0){cw::probeRemoteEditor(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-touch-probe")==0){cw::probeRemoteTouch(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-edits-probe")==0){cw::probeRemoteEdits(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-automation-probe")==0){cw::probeRemoteAutomation(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-engine-probe")==0){cw::probeRemoteEngine(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]),argc>3 && std::strcmp(argv[3],"--expect-crash")==0);return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-instrument-probe")==0){cw::probeRemoteInstrument(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]),argc>3 && std::strcmp(argv[3],"--expect-crash")==0);return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-restart-probe")==0){cw::probeRemoteRestart(cw::currentExecutable(),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-layout-probe")==0){cw::probeRemoteInitialLayout(cw::currentExecutable(),cw::pathFromUtf8(argv[2]));return 0;}
        if(argc>3 && std::strcmp(argv[1],"--plugin-remote-latency-audio-probe")==0){cw::probeRemoteLatencyAudio(cw::currentExecutable(),cw::pathFromUtf8(argv[2]),cw::pathFromUtf8(argv[3]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-remote-inputs-probe")==0){cw::probeRemoteInputs(cw::currentExecutable(),cw::pathFromUtf8(argv[2]),argc>3 && std::strcmp(argv[3],"--state-change")==0);return 0;}
        if(argc>3 && std::strcmp(argv[1],"--plugin-sidechain-probe")==0){cw::probePluginSidechain(cw::currentExecutable(),std::filesystem::absolute(cw::pathFromUtf8(argv[2])),cw::pathFromUtf8(argv[3]));return 0;}
        if(argc>3 && std::strcmp(argv[1],"--plugin-worker-pipeline-probe")==0){cw::probePluginRenderPipeline(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]),cw::pathFromUtf8(argv[3]));return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-async-probe")==0){cw::probePluginWorkerAsync(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]),argc>3 && std::strcmp(argv[3],"--expect-crash")==0,argc>3 && std::strcmp(argv[3],"--verify-buses")==0,argc>3 && std::strcmp(argv[3],"--verify-controls")==0);return 0;}
        if(argc>2 && std::strcmp(argv[1],"--plugin-worker-probe")==0){cw::probePluginWorker(std::filesystem::absolute(cw::pathFromUtf8(argv[0])),cw::pathFromUtf8(argv[2]),argc>3 && std::strcmp(argv[3],"--expect-crash")==0,argc>3 && std::strcmp(argv[3],"--verify-parameters")==0,argc>3 && std::strcmp(argv[3],"--verify-state")==0);return 0;}
        if (argc > 2 && std::strcmp(argv[1], "--render-demo") == 0) {
            cw::exportWav(cw::demoDocument(),
                          base / "resources/soundfonts/UprightPianoKW-small.sf2",
                          cw::pathFromUtf8(argv[2]));
            std::cout << "Demo WAV rendered\n";
            return 0;
        }
        if(argc>3 && std::strcmp(argv[1],"--probe-plugin")==0){
            nlohmann::json report={{"path",argv[2]},{"sampleRate",48000},{"blockFrames",256},{"ok",false}};
            try{
                const bool isolated=std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--isolated")==0;});
                report["hostingMode"]=isolated?"isolated worker":"in-process probe";
                report["latencyIncludesBridge"]=isolated;
                const auto path=cw::pathFromUtf8(argv[2]);
                std::optional<cw::HostPitchConfig> hostPitch;
                for(int i=4;i<argc;++i)if(std::strcmp(argv[i],"--host-pitch")==0){
                    if(++i==argc)throw std::runtime_error("Missing host pitch mode");
                    hostPitch.emplace();
                    if(std::strcmp(argv[i],"time")==0)hostPitch->mode=cw::HostPitchMode::KeepTime;
                    else if(std::strcmp(argv[i],"resample")!=0)throw std::runtime_error("Invalid host pitch mode");
                    report["hostPitch"]=argv[i];
                    // Allow a full chord, its release and the next chord.
                    hostPitch->voices=6;
                }
                auto create=[&](const std::string &initial=std::string{}){
                    const auto settings=hostPitch && initial.empty() ? cw::pluginStateWithHostPitch(initial,hostPitch) : initial;
                    auto source=isolated?cw::makeRemotePlugin(cw::currentExecutable(),path,48000,0,settings)
                                        :cw::makePlugin(path,48000,0,settings);
                    // Match the playback graph. CLAP can publish a port or
                    // latency change on activation, before rendering starts.
                    if(cw::pluginFileKind(path)=="clap" && source->processingSuspendedForRestart()){
                        report["startupRefresh"]=true;
                        if(!source->refreshStoppedMetadata(false))
                            throw std::runtime_error("CLAP probe could not stabilize audio ports or latency");
                    }
                    return source;
                };
                auto plugin=create();
                report["pitchCapabilities"]={{"livePitch",plugin->supportsLivePitch()},
                    {"pressure",plugin->supportsPressure()},{"brightness",plugin->supportsBrightness()},
                    {"mpeMasterPitch",plugin->supportsMpeMasterPitch()},
                    {"explicitMidiChannelMask",plugin->midiNoteChannelMask()}};
                report["mpeOutputConfiguration"]=nullptr;
                if(const auto mpe=plugin->mpeOutputConfiguration())report["mpeOutputConfiguration"]={
                    {"zone",mpe->upper?"upper":"lower"},{"managerChannel",mpe->manager()+1},
                    {"members",mpe->members},{"memberBendSemitones",mpe->bendSemitones}};
                report["pitchCapabilityEvidence"]="Host-selected route metadata only; configured MPE preferences do not prove an active MIDI-MPE route or correct plugin response.";
                report["pitchSupport"]=plugin->pitchSupport();report["outputs"]=nlohmann::json::array();
                for(const auto &port:plugin->outputBusInfo())report["outputs"].push_back({{"id",port.id},{"name",port.name},{"channels",port.channels},{"main",port.main},{"stableId",port.stableId}});
                report["inputBusCount"]=plugin->inputBusCount();report["inputs"]=nlohmann::json::array();
                for(const auto &port:plugin->inputBusInfo())report["inputs"].push_back({{"id",port.id},{"name",port.name},{"channels",port.channels},{"main",port.main},{"stableId",port.stableId}});
                report["latencyFrames"]=plugin->latencyFrames();report["parameterCount"]=plugin->parameters().size();
                report["parameters"]=nlohmann::json::array();for(const auto &parameter:plugin->parameters())report["parameters"].push_back({{"id",parameter.id},{"name",parameter.name},{"value",parameter.value},{"hidden",parameter.hidden}});
                plugin->setOfflineRender(true);plugin->setTransport(120,0,4,4,true,false,0,4);
                const bool hasKey=argc>4 && std::strncmp(argv[4],"--",2)!=0;
                const int key=hasKey?std::stoi(argv[4]):69;
                if(key<0 || key>127)throw std::runtime_error("Probe key must be 0..127");
                report["noteKey"]=key;const double frequency=440*std::exp2((key-69)/12.);
                for(int arg=hasKey?5:4;arg<argc;++arg)if(std::strcmp(argv[arg],"--parameter")==0){
                    if(arg+2>=argc)throw std::runtime_error("Parameter probe requires ID and normalized value");
                    const auto rawId=std::stoull(argv[++arg]);const double value=std::stod(argv[++arg]);
                    if(rawId>UINT32_MAX || !std::isfinite(value) || value<0 || value>1)throw std::runtime_error("Invalid probe parameter");
                    const auto id=std::uint32_t(rawId);const auto available=plugin->parameters();
                    if(std::none_of(available.begin(),available.end(),[&](const auto &p){return p.id==id;}))throw std::runtime_error("Probe parameter not found");
                    plugin->setParameter(id,value);
                    std::array<float,512> settle{};plugin->render(settle.data(),256);plugin->mainThreadTick();
                    if(plugin->takeProcessingError() || plugin->takeRestartRequest())throw std::runtime_error("Parameter application failed");
                    const auto applied=plugin->parameters();const auto found=std::find_if(applied.begin(),applied.end(),[&](const auto &p){return p.id==id;});
                    if(found==applied.end() || std::abs(found->value-value)>1e-5)throw std::runtime_error("Probe parameter value not applied");
                    report["parameterEdits"].push_back({{"id",id},{"value",value},{"observed",found->value}});
                }
                const bool projectSnapshot=hostPitch || std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--project-state-roundtrip")==0;});
                const auto state=plugin->saveState();report["stateBytes"]=state.size();
                // Capture both restore paths before processing: the reference and
                // restored instances must begin at the same point in the probe.
                const auto projectState=projectSnapshot?cw::capturePluginState(*plugin):std::string{};
                if(hostPitch && cw::pluginHostPitch(projectState)!=hostPitch)
                    throw std::runtime_error("Host pitch setting lost on project state capture");
                const auto parameters=plugin->parameters();
                report["stateCapturePoint"]="before note and reference rendering";
                report["noteHz"]=frequency;report["noteAccepted"]=plugin->noteOn(1,frequency,.8);
                const bool sineInput=std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--sine-input")==0;});
                report["inputSignal"]=sineInput ? "440 Hz stereo sine, amplitude 0.1" : "silence";
                std::array<float,512> audio{},busAudio{},inputAudio{};double peak=0;std::vector<double> busPeaks(plugin->outputBusCount(),0);
                std::vector<float> referenceAudio;referenceAudio.reserve(128*512);
                for(int block=0;block<128;++block){
                    if(sineInput){for(int frame=0;frame<256;++frame){const float value=float(.1*std::sin(2*3.141592653589793*440*(block*256+frame)/48000.));inputAudio[frame*2]=inputAudio[frame*2+1]=value;}plugin->setAudioInput(inputAudio.data());}
                    plugin->setEventProjectFrame(block*256);plugin->render(audio.data(),256);
                    if(plugin->takeProcessingError())throw std::runtime_error("Plugin processing failed during probe at block "+std::to_string(block));
                    if(plugin->takeRestartRequest())throw std::runtime_error("Plugin requested reconfiguration during probe at block "+std::to_string(block));
                    referenceAudio.insert(referenceAudio.end(),audio.begin(),audio.end());
                    for(float value:audio){if(!std::isfinite(value))throw std::runtime_error("Nonfinite plugin audio");peak=std::max(peak,std::abs(double(value)));}
                    for(std::size_t bus=0;bus<busPeaks.size();++bus){if(!plugin->copyOutputBus(bus,busAudio.data(),256))throw std::runtime_error("Output bus unavailable");for(float value:busAudio){if(!std::isfinite(value))throw std::runtime_error("Nonfinite bus audio");busPeaks[bus]=std::max(busPeaks[bus],std::abs(double(value)));}}
                }
                plugin->noteOff(1);plugin->silence();plugin->mainThreadTick();
                report["peak"]=peak;report["busPeaks"]=busPeaks;report["audible"]=peak>1e-8;
                report["stateRestoreMode"]=projectSnapshot ? "project native state plus parameter snapshot" : "native state only";
                report["stateRestoreLifecycle"]=projectSnapshot?"factory initial state before publication":"existing instance state load";
                auto restored=create(projectState);
                if(hostPitch && cw::activeHostPitch(*restored)!=hostPitch)
                    throw std::runtime_error("Host pitch setting lost on project state reload");
                if(!projectSnapshot)restored->loadState(state);
                report["restoredInputBusCount"]=restored->inputBusCount();
                const auto restoredParameters=restored->parameters();
                report["stateParameterComparisons"]=nlohmann::json::array();
                bool missingParameter=false;double error=0;
                for(const auto &parameter:parameters){
                    const auto found=std::find_if(restoredParameters.begin(),restoredParameters.end(),[&](const auto &other){return other.id==parameter.id;});
                    if(found==restoredParameters.end()){missingParameter=true;report["stateParameterComparisons"].push_back({{"id",parameter.id},{"name",parameter.name},{"expected",parameter.value},{"missing",true}});continue;}
                    const auto difference=std::abs(parameter.value-found->value);error=std::max(error,difference);
                    report["stateParameterComparisons"].push_back({{"id",parameter.id},{"name",parameter.name},{"expected",parameter.value},{"restored",found->value},{"error",difference}});
                }
                report["stateParameterError"]=error;report["stateParametersMatch"]=!missingParameter && error<=1e-5;
                restored->setOfflineRender(true);restored->setTransport(120,0,4,4,true,false,0,4);
                report["restoredNoteAccepted"]=restored->noteOn(1,frequency,.8);
                double restoredPeak=0,audioError=0;
                for(int block=0;block<128;++block){
                    if(sineInput){for(int frame=0;frame<256;++frame){const float value=float(.1*std::sin(2*3.141592653589793*440*(block*256+frame)/48000.));inputAudio[frame*2]=inputAudio[frame*2+1]=value;}restored->setAudioInput(inputAudio.data());}
                    restored->setEventProjectFrame(block*256);restored->render(audio.data(),256);
                    if(restored->takeProcessingError() || restored->takeRestartRequest())throw std::runtime_error("Restored processing failed or requested reconfiguration");
                    for(std::size_t i=0;i<audio.size();++i){if(!std::isfinite(audio[i]))throw std::runtime_error("Restored nonfinite audio");restoredPeak=std::max(restoredPeak,std::abs(double(audio[i])));audioError=std::max(audioError,std::abs(double(audio[i])-referenceAudio[block*512+i]));}
                }
                restored->noteOff(1);restored->silence();
                report["restoredPeak"]=restoredPeak;report["stateAudioMaxError"]=audioError;
                report["stateAudioMatches"]=audioError<=1e-6;
                report["stateAudioMatchScope"]="32768 frames, initial saved state, identical input/note; differences may include plugin randomness";
                if(missingParameter)throw std::runtime_error("Restored parameter missing");
                if(error>1e-5)throw std::runtime_error("State parameter roundtrip differs");
                if(std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--pitch-chords")==0;}))
                    report["pitchProbe"]=cw::probePluginPitch(*restored);
                if(hostPitch){
                    if(cw::activeHostPitch(*restored)!=hostPitch)
                        throw std::runtime_error("Restored host pitch settings differ");
                    const auto stats=cw::hostPitchStats(*restored);
                    report["voicePool"]={{"starts",stats.starts},{"stolen",stats.stolen},{"rejected",stats.rejected},
                        {"faults",stats.faults},{"capacity",stats.capacity},{"peak",stats.peak}};
                    if(stats.faults || stats.rejected || stats.stolen)throw std::runtime_error("Host pitch voice loss during probe");
                }
                report["ok"]=true;
            }catch(const std::exception &e){report["error"]=e.what();}
            std::ofstream file(cw::pathFromUtf8(argv[3]));if(!file)throw std::runtime_error("Cannot write plugin probe report");file<<report.dump(2);
            return report["ok"].get<bool>()?0:1;
        }
        if (argc > 3 && std::strcmp(argv[1], "--scan-plugin") == 0) {
            nlohmann::json report;
            try {
                const auto path=cw::pathFromUtf8(argv[2]);
                const bool notePorts=argc==5 && std::string_view(argv[4])=="--clap-note-ports";
                cw::ClapNotePortScan scan;
                auto plugin=notePorts?cw::makeClap(path,48000,0,scan):cw::makePlugin(path,48000,0,{});
                report = {{"ok", true},
                          {"pitchSupport", plugin->pitchSupport()},
                          {"parameters", plugin->parameters().size()}};
                if(notePorts){
                    auto inputs=nlohmann::json::array();
                    for(const auto &port:scan.inputs)
                        inputs.push_back({{"index",port.index},{"id",port.id},{"name",port.name},
                                          {"supportedDialects",port.supportedDialects},{"preferredDialect",port.preferredDialect}});
                    nlohmann::json selected=nullptr;
                    if(scan.selectedInput){
                        const auto &port=*scan.selectedInput;
                        selected={{"index",port.index},{"id",port.id},{"dialect",port.dialect}};
                    }
                    report["clapNotePorts"]={{"descriptorId",scan.descriptorId},{"descriptorVersion",scan.descriptorVersion},
                        {"hasNotePorts",scan.hasNotePorts},{"inputs",std::move(inputs)},{"selectedInput",std::move(selected)}};
                }
            } catch (const std::exception &e) {
                report = {{"ok", false}, {"error", e.what()}};
            }
            std::ofstream file(cw::pathFromUtf8(argv[3]));
            file << report.dump(2,' ',false,nlohmann::json::error_handler_t::replace);
            file.close();
            if(!file)throw std::runtime_error("Cannot write plugin scan report");
            return report["ok"].get<bool>() ? 0 : 1;
        }
        if (argc > 2 && std::strcmp(argv[1], "--capture-smoke-test") == 0) {
            auto inputs = cw::MiniaudioBackend::inputs();
            if (inputs.empty())
                throw std::runtime_error("No WASAPI capture endpoints");
            auto path = cw::pathFromUtf8(argv[2]);
            cw::AudioRecorder recorder(path, 48000, 1, 48000);
            cw::MiniaudioCapture capture(recorder, inputs.front().id, 48000, 1, 256);
            capture.start();
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            capture.stop();
            recorder.finish();
            if (recorder.frames() < 2)
                throw std::runtime_error("Capture returned no frames");
            std::cout << "WASAPI capture PASS: " << capture.sampleRate() << " Hz, "
                      << recorder.frames() << " frames, dropped " << recorder.droppedFrames()
                      << ", input peak " << recorder.peak() << "\n";
            return 0;
        }
#ifdef _WIN32
        if(argc>1 && std::strcmp(argv[1],"--plugin-device-stop-smoke-test")==0){
            auto fixture=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
            auto document=cw::demoDocument();document.channels[0].kind="clap";document.channels[0].asset=cw::pathToUtf8(fixture);
            auto engineOwner=std::make_unique<cw::AudioEngine>();auto &engine=*engineOwner;cw::MiniaudioBackend device(engine);
            engine.prepare(document,base,device.sampleRate());
            auto module=GetModuleHandleW(fixture.c_str());
            auto count=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_lifecycle"));
            if(!count)throw std::runtime_error("CLAP lifecycle fixture unavailable");
            const auto wrong=count(3);float peak=0;
            for(int cycle=0;cycle<4;++cycle){
                const auto before=engine.position();device.start();
                for(int i=0;i<4;++i){std::this_thread::sleep_for(std::chrono::milliseconds(40));peak=std::max(peak,engine.peak());}
                // Exercise a normal stop, back-to-back transport restarts and
                // the final join. The plugin must always release on its worker.
                if(!(cycle==1 || cycle==2 ? device.stopForTransport() : device.stop()) || device.running())
                    throw std::runtime_error("Audio-thread stop handshake timed out");
                if(engine.position()<=before || count(3)!=wrong)throw std::runtime_error("CLAP stopped on wrong thread or failed resume");
            }
            if(peak<=1e-5)throw std::runtime_error("CLAP device output silent");
            std::cout<<"CLAP WASAPI stop/resume PASS: wrong-thread stop delta 0, peak "<<peak<<"\n";return 0;
        }
#endif
        if (argc > 1 && std::strcmp(argv[1], "--device-settings-smoke-test") == 0) {
            auto outputs = cw::MiniaudioBackend::outputs();
            if (outputs.empty())
                throw std::runtime_error("No WASAPI output endpoints");
            auto engineOwner=std::make_unique<cw::AudioEngine>();auto &engine=*engineOwner;
            for (auto rate : {44100u, 48000u, 96000u}) {
                cw::AudioDeviceSettings settings{outputs.front().id, rate,
                                                 rate == 96000 ? 1024u : 128u};
                cw::MiniaudioBackend device(engine, settings);
                engine.prepare(cw::demoDocument(), base, device.sampleRate());
                device.start();
                float peak = 0;
                for (int i = 0; i < 8; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    peak = std::max(peak, engine.peak());
                }
                if(!device.stop())throw std::runtime_error("Device stop handshake timed out");
                if (device.sampleRate() != rate || engine.position() == 0 || peak <= 1e-5)
                    throw std::runtime_error("Configured device did not produce audio");
                std::cout << "Device settings PASS: requested " << rate << "/"
                          << settings.bufferFrames << ", engine " << device.sampleRate()
                          << ", native " << device.nativeSampleRate() << "/" << device.period()
                          << ", peak " << peak << "\n";
            }
            try {
                cw::MiniaudioBackend invalid(engine, {"missing-endpoint", 48000, 256});
                throw std::runtime_error("Missing endpoint was silently accepted");
            } catch (const std::exception &e) {
                if (std::string(e.what()).find("Selected output unavailable") == std::string::npos)
                    throw;
            }
            std::cout << "Missing endpoint rejection PASS\n";
            return 0;
        }
        if (argc > 1 && std::strcmp(argv[1], "--audition-audio-smoke-test") == 0) {
            auto engineOwner=std::make_unique<cw::AudioEngine>();auto &engine=*engineOwner;
            cw::MiniaudioBackend device(engine);
            auto d = cw::demoDocument();
            engine.prepare(d, base / "resources/soundfonts/UprightPianoKW-small.sf2",
                           device.sampleRate());
            engine.setAuditionOnly(true);
            device.start();
            engine.previewNote((std::uint64_t(1) << 63) | 1, 0, 440, .5, true);
            float peak = 0;
            for (int i = 0; i < 8; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                peak = std::max(peak, engine.peak());
            }
            engine.previewNote((std::uint64_t(1) << 63) | 1, 0, 440, .5, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            device.stop();
            if (peak <= 1e-5)
                throw std::runtime_error("WASAPI keyboard audition produced no audio");
            engine.prepare(d, base / "resources/soundfonts/UprightPianoKW-small.sf2",
                           device.sampleRate());
            device.start();
            std::this_thread::sleep_for(std::chrono::milliseconds(180));
            device.stop();
            auto paused = engine.position();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (engine.position() != paused)
                throw std::runtime_error("Paused device advanced transport");
            device.start();
            std::this_thread::sleep_for(std::chrono::milliseconds(160));
            device.stop();
            if (engine.position() <= paused)
                throw std::runtime_error("Resume failed");
            std::cout << "WASAPI audition PASS: " << device.sampleRate() << " Hz, "
                      << device.period() << " frames, peak " << peak << "; pause " << paused
                      << ", resumed " << engine.position() << "\n";
            return 0;
        }
        if (argc > 1 && std::strcmp(argv[1], "--audio-smoke-test") == 0) {
            auto engineOwner=std::make_unique<cw::AudioEngine>();auto &engine=*engineOwner;
            cw::MiniaudioBackend device(engine);
            engine.prepare(cw::demoDocument(),
                           base / "resources/soundfonts/UprightPianoKW-small.sf2",
                           device.sampleRate());
            device.start();
            std::this_thread::sleep_for(std::chrono::milliseconds(1800));
            device.stop();
            std::cout << "WASAPI " << device.sampleRate() << " Hz, period " << device.period()
                      << ", rendered " << engine.position() << " frames, final peak "
                      << engine.peak() << "\n";
            return engine.position() > 0 ? 0 : 1;
        }
        if (argc > 1 && std::strcmp(argv[1], "--midi-open-smoke-test") == 0) {
            if(argc<3 || argc>4)throw std::invalid_argument("Usage: --midi-open-smoke-test input-id [listen-ms]");
            const auto port=midiProbeArgument(argv[2],"Invalid MIDI input port ID");
            const auto duration=argc==4?midiProbeArgument(argv[3],"Invalid MIDI listen duration"):500u;
            if(!duration || duration>30000)throw std::invalid_argument("MIDI listen duration must be 1-30000 ms");
#ifdef _WIN32
            const auto ports=cw::MidiInputPort::devices();
            const auto selected=std::find_if(ports.begin(),ports.end(),[&](const auto &device){return device.id==port;});
            if(selected==ports.end())throw std::invalid_argument("Selected MIDI input port is unavailable");
            cw::MidiInputPort input(*selected,true);
#else
            cw::MidiInputPort input(port);
#endif
            unsigned messages=0,noteOns=0,noteOffs=0,timestamped=0,sysEx=0;
            const auto drain=[&]{
                constexpr unsigned drainLimit=256;
                for(unsigned i=0;i<drainLimit;++i){
                    const auto message=input.popStamped();
                    if(!message)break;
                    ++messages;
                    if(message->timestampNs)++timestamped;
                    if(const auto note=cw::decodeMidi(message->packed)){
                        const auto status=note->status&0xf0;
                        if(status==0x90 && note->value)++noteOns;
                        if(status==0x80 || (status==0x90 && !note->value))++noteOffs;
                    }
                }
                for(unsigned i=0;i<drainLimit && input.popSysEx();++i)++sysEx;
            };
            const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(duration);
            do{
                drain();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }while(std::chrono::steady_clock::now()<end);
            input.stopReceiving();
            drain(); // Reset can still return a completed SysEx buffer.
            const auto errors=input.takeSysExErrors();
            if(input.takeFailure() || errors)
                throw std::runtime_error("MIDI input reported a driver or shutdown error (SysEx flags "+std::to_string(errors)+").");
            std::cout<<"MIDI open/start/close PASS: input "<<port<<", short "<<messages
                     <<", timestamped "<<timestamped<<", Note On "<<noteOns
                     <<", Note Off "<<noteOffs<<", SysEx "<<sysEx<<'\n';
            return 0;
        }
        if (argc > 1 && std::strcmp(argv[1], "--midi-device-smoke-test") == 0) {
            auto devices = cw::MidiInputPort::devices();
            std::cout << "WinMM MIDI inputs: " << devices.size() << "\n";
            for (const auto &device : devices)
                std::cout << device.id << ": " << device.name << "\n";
            constexpr unsigned invalidPort=0xfffffffeu; // UINT_MAX is reserved for the mapper.
            try {
                cw::MidiInputPort invalid(invalidPort);
                throw std::runtime_error("Invalid MIDI device accepted");
#ifdef _WIN32
            } catch (const cw::WinMidiPortError &e) {
                if(e.operation!="midiInOpen" || e.portId!=invalidPort || e.result!=MMSYSERR_BADDEVICEID)throw;
#else
            } catch (const std::exception &e) {
                if (std::string(e.what()).find("MIDI input:") != 0)
                    throw;
#endif
            }
#ifdef _WIN32
            for(const auto &device:cw::midiLoopbackOutputs())
                std::cout<<"out "<<device.id<<": "<<device.name<<'\n';
#endif
            std::cout << "Invalid MIDI endpoint rejection PASS\n";
            return 0;
        }
        if (argc > 1 && (std::strcmp(argv[1], "--ui-screenshots") == 0 || std::strcmp(argv[1], "--ui-test") == 0)) {
            const bool test = std::strcmp(argv[1], "--ui-test") == 0;
            const int outputIndex = test ? 3 : 2;
            if(argc <= outputIndex)throw std::runtime_error("UI command requires an output directory (and --ui-test requires a case name)");
            cw::Language language = cw::Language::English;
            bool light = false;
            bool texturePresent=false;
            std::filesystem::path fixture;
            for (int i = outputIndex + 1; i < argc; ++i) {
                if(std::strcmp(argv[i],"--texture-present")==0){texturePresent=true;continue;}
                if(std::strcmp(argv[i],"--software-present")==0){texturePresent=false;continue;}
                if(i + 1 >= argc)throw std::runtime_error("Missing UI option value");
                if (std::strcmp(argv[i], "--language") == 0) {
                    const std::string_view locale=argv[++i];
                    if(test && locale=="ja" && (std::string_view(argv[2]).starts_with("raster-") ||
                       std::string_view(argv[2])=="drum-pads" || std::string_view(argv[2])=="channel-panels" ||
                       std::string_view(argv[2])=="audio-graph-edit" || std::string_view(argv[2])=="midi-drops" ||
                       std::string_view(argv[2])=="plugin-auto-pitch" ||
                       std::string_view(argv[2]).starts_with("plugin-program-preset-host-pitch") ||
                       std::string_view(argv[2])=="beginner-guide" || std::string_view(argv[2])=="keyboard-fifths" ||
                       std::string_view(argv[2])=="guide-walkthrough" || std::string_view(argv[2])=="timeline-zoom" ||
                       std::string_view(argv[2])=="roll"))
                        language=cw::Language(cw::readLanguagePack(base/"resources/language-packs/ja.json").translations);
                    else language=locale=="zh"?cw::Language::Chinese:cw::Language::English;
                }
                else if (std::strcmp(argv[i], "--theme") == 0) light = std::strcmp(argv[++i], "light") == 0;
                else if (std::strcmp(argv[i], "--fixture") == 0 || std::strcmp(argv[i], "--plugin-fixture") == 0)
                    fixture = cw::pathFromUtf8(argv[++i]);
                else throw std::runtime_error("Unknown UI option");
            }
            return test ? cw::runUiTest(base, cw::pathFromUtf8(argv[outputIndex]), language, light, argv[2],fixture,texturePresent)
                        : cw::runUiScreenshots(base, cw::pathFromUtf8(argv[outputIndex]), language, light);
        }
        std::filesystem::path user;
        std::optional<std::string> requestedLanguage;
        std::optional<bool> requestedLightTheme;
        bool softwareOnly=true;
        bool suspendExtensions=false;
        for(int i=1;i<argc;++i){
            const std::string_view option=argv[i];
            if(option=="--user-data-dir"){
                if(i+1==argc || !argv[i+1][0] || std::string_view(argv[i+1]).starts_with("--"))
                    throw std::runtime_error("--user-data-dir requires a directory");
                user=std::filesystem::absolute(cw::pathFromUtf8(argv[++i]));
            }else if(option=="--language" && i+1<argc){
                requestedLanguage=argv[++i];
            }else if(option=="--theme" && i+1<argc){
                requestedLightTheme=std::string_view(argv[++i])!="dark";
            }else if(option=="--no-extensions")suspendExtensions=true;
            else if(option=="--texture-present")softwareOnly=false;
            else if(option=="--software-present")softwareOnly=true;
        }
        SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI,"composition");
        if (!SDL_Init(SDL_INIT_VIDEO))
            throw std::runtime_error(SDL_GetError());
        auto *window = SDL_CreateWindow("Centweave", 1440, 900, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!window)
            throw std::runtime_error(SDL_GetError());
#ifdef _WIN32
        cw::setApplicationWindowOwner(static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window),SDL_PROP_WINDOW_WIN32_HWND_POINTER,nullptr)));
#endif
        const auto iconPath = cw::pathToUtf8(base / "resources/centweave-icon.png");
        if (auto *icon = SDL_LoadPNG(iconPath.c_str())) {
            SDL_SetWindowIcon(window, icon);
            SDL_DestroySurface(icon);
        }
        SDL_SetWindowMinimumSize(window, 800, 500);
        if(user.empty()){
            auto *prefs=SDL_GetPrefPath("BingAlpha","Centweave");
            user=prefs?cw::pathFromUtf8(prefs):base/"user-data";
            SDL_free(prefs);
        }
        cw::gui::Font font;
        font.load(base / "resources/fonts/CentweaveSansSC-Regular.ttf");
        cw::gui::Gui gui(font);
        gui.clipboardGet = [] {
            std::string text;
            if (char *clip = SDL_GetClipboardText()) {text = clip;SDL_free(clip);}
            return text;
        };
        gui.clipboardSet = [](const std::string &text) {SDL_SetClipboardText(text.c_str());};
        {
            // Keep the controller and its two audio engines off the Windows
            // main-thread stack; native dialogs and audio probes need headroom.
            cw::PluginRestartWake pluginRestartWake;
            auto appOwner = std::make_unique<cw::AppShell>(base, user, true, suspendExtensions,
                                                           /*shareGuiVst2Owner=*/true);
            auto &app = *appOwner;
#ifdef _WIN32
            std::unique_ptr<cw::ModalPluginWindows> modalPluginWindows;
#endif
            const auto updateSystemLocale = [&] {
                std::string tag;
                if (auto *locales = SDL_GetPreferredLocales(nullptr)) {
                    if (locales[0] && locales[0]->language) {
                        tag = locales[0]->language;
                        if (locales[0]->country) tag += std::string("-") + locales[0]->country;
                    }
                    SDL_free(locales);
                }
                app.setSystemLocale(tag);
            };
            updateSystemLocale();
            if (requestedLightTheme) app.setUiTheme(*requestedLightTheme ? "light" : "dark");
            if (requestedLanguage) app.setUiLanguage(*requestedLanguage);
            cw::MainWindowChrome chrome(window);
            chrome.enable(app.themedWindowFrame());
            std::array<SDL_Cursor *, 9> cursors{};
            cw::gui::Cursor shownCursor = cw::gui::Cursor::Arrow;
            cw::gui::Surface surface;
            cw::WindowPresenter presenter(window,softwareOnly);
            cw::gui::ParallelRenderer rasterizer;
            cw::gui::Input input;
            const auto mainWindowId=SDL_GetWindowID(window);
            cw::WindowFileDrops fileDrops(mainWindowId);
            cw::gui::Id textOwner=0;
            cw::WindowDropModifiers dropModifiers(mainWindowId, [] {
#ifdef _WIN32
                // The legacy WM_DROPFILES message has no release modifiers.
                return (GetAsyncKeyState(VK_MENU)&0x8000)!=0;
#else
                return (SDL_GetModState()&SDL_KMOD_ALT)!=0;
#endif
            });
            std::string title;
            std::uint64_t lastHash = 0, lastFrameHash = 0;
            float lastScale = 0;
            using Clock = std::chrono::steady_clock;
            const auto start = Clock::now();
            cw::PluginRestartFrameSchedule restartFrames(start);
            bool done = false, redraw = true;
            std::optional<SDL_Event> deferredFocus;
            bool focusLostWithoutFrame=false;
            while (!done) {
                const auto now = Clock::now();
                const bool paintDue = restartFrames.overdue(now);
                // Sleep until input arrives unless something is animating or
                // a deferred frame is due.
                const double appDelay = app.eventWaitSeconds();
                const double delay = restartFrames.waitLimit(now, std::min(gui.redrawDelay(), appDelay));
                const int waitMs = std::max(1, int(delay * 1000));
                SDL_Event event;
                bool got;
                if (deferredFocus) {
                    event = *deferredFocus;
                    deferredFocus.reset();
                    got = true;
                } else if (redraw || paintDue) {
                    got = SDL_PollEvent(&event);
#ifdef _WIN32
                } else if (appDelay <= .002) {
                    // A short Windows message wait can round up to a full system tick.
                    // SDL_Delay uses a high-resolution waitable timer when available.
                    got = SDL_PollEvent(&event);
                    if (!got) {
                        SDL_Delay(waitMs);
                        got = SDL_PollEvent(&event);
                    }
#endif
                } else {
                    got = SDL_WaitEventTimeout(&event, waitMs);
                }
                input.presses = input.releases = {};
                input.leftPressMods.reset();
                input.leftPressPosition.reset();
                unsigned eventMods=input.mods;
                input.wheel = {};
                input.text.clear();
                input.textOwner=textOwner;
                input.keys.clear();
                input.focusLost = false;
                input.compositionHandled=!input.composition.empty();
                bool restartWake = false;
                bool uiEvent = false;
                while (got) {
                    if (pluginRestartWake.type() && event.type == pluginRestartWake.type()) {
                        restartWake = true;
                        got = SDL_PollEvent(&event);
                        continue;
                    }
                    uiEvent = true;
                    if(input.focusLost && event.type==SDL_EVENT_WINDOW_FOCUS_GAINED && event.window.windowID==mainWindowId){
                        // Finish cancelling the previous focus session before
                        // dispatching input addressed to the newly focused window.
                        deferredFocus = event;
                        break;
                    }
                    switch (event.type) {
                    case SDL_EVENT_RENDER_DEVICE_RESET: case SDL_EVENT_RENDER_TARGETS_RESET:
                        presenter.invalidate();lastScale=0;break;
                    case SDL_EVENT_WINDOW_EXPOSED: case SDL_EVENT_WINDOW_RESTORED:
                        lastScale=0;break;
                    case SDL_EVENT_QUIT: app.requestClose(); break;
                    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                        if(event.window.windowID==mainWindowId)app.requestClose();
                        break;
                    case SDL_EVENT_LOCALE_CHANGED: updateSystemLocale(); redraw = true; break;
                    case SDL_EVENT_MOUSE_MOTION:
                        if(event.motion.windowID==mainWindowId)input.mouse={event.motion.x,event.motion.y};
                        break;
                    case SDL_EVENT_MOUSE_BUTTON_DOWN:
                    case SDL_EVENT_MOUSE_BUTTON_UP: {
                        if(event.button.windowID!=mainWindowId)break;
                        const int button = event.button.button == SDL_BUTTON_LEFT ? 0 : event.button.button == SDL_BUTTON_RIGHT ? 1 : event.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
                        input.mouse = {event.button.x, event.button.y};
                        if (button < 0) break;
                        bool closeRequested = false;
                        if (chrome.mouseButton(event.button, input.buttons[std::size_t(button)], closeRequested)) {
                            if (closeRequested) app.requestClose();
                            break;
                        }
                        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                            if(button==0){input.leftPressMods=eventMods;input.leftPressPosition=input.mouse;}
                            ++input.presses[std::size_t(button)];
                            input.clickCount[std::size_t(button)] = event.button.clicks;
                            input.buttons[std::size_t(button)] = true;
                        } else {
                            ++input.releases[std::size_t(button)];
                            input.buttons[std::size_t(button)] = false;
                        }
                        break;
                    }
                    case SDL_EVENT_MOUSE_WHEEL:
                        if(event.wheel.windowID==mainWindowId){
                            input.wheel.x+=event.wheel.x;
                            input.wheel.y+=event.wheel.y;
                        }
                        break;
                    case SDL_EVENT_KEY_DOWN:
                    case SDL_EVENT_KEY_UP: {
                        if(event.key.windowID!=mainWindowId)break;
                        eventMods=translateMods(event.key.mod);
                        const auto key = translateKey(event.key.key);
                        if(key == Key::None)break;
                        const bool down = event.type == SDL_EVENT_KEY_DOWN;
                        input.heldKeys[std::size_t(key)] = down;
                        if(down)input.keys.push_back({key, translateMods(event.key.mod), event.key.repeat});
                        break;
                    }
                    case SDL_EVENT_TEXT_EDITING:
                        if(textOwner && !input.focusLost && event.edit.windowID==mainWindowId){
                            input.composition=event.edit.text?event.edit.text:"";
                            input.compositionStart=event.edit.start;
                            input.compositionLength=event.edit.length;
                            input.compositionHandled=input.compositionHandled || !input.composition.empty();
                        }
                        break;
                    case SDL_EVENT_TEXT_INPUT:
                        cw::receiveWindowText(input, mainWindowId, event.text);
                        break;
                    case SDL_EVENT_DROP_BEGIN:
                    case SDL_EVENT_DROP_FILE:
                        fileDrops.receive(event.drop);
                        break;
                    case SDL_EVENT_DROP_COMPLETE:
                        if(event.drop.windowID==mainWindowId)
                            fileDrops.receive(event.drop,dropModifiers.take(event.drop.timestamp));
                        break;
                    case SDL_EVENT_WINDOW_FOCUS_LOST:
                            if(event.window.windowID==mainWindowId){
                                chrome.cancelCapture();
                                input.focusLost=true;input.buttons={};input.heldKeys={};eventMods=0;
                            }
                        break;
                    default: break;
                    }
                    got = SDL_PollEvent(&event);
                }
                // A restart wake can arrive while waiting with the normal
                // frame timeout. Service it even if the earlier delay was idle.
                if (restartFrames.defer(Clock::now(), restartWake || appDelay <= .002,
                                        uiEvent || redraw || gui.anyActive())) {
                    app.tick();
                    done = app.closeApproved();
                    continue;
                }
                input.mods = translateMods(SDL_GetModState());
                chrome.enable(app.themedWindowFrame());
                int width = 0, height = 0;
                SDL_GetWindowSize(window, &width, &height);
                int pixelWidth = 0, pixelHeight = 0;
                SDL_GetWindowSizeInPixels(window, &pixelWidth, &pixelHeight);
                // A minimized window can still report a positive temporary client
                // size. Feeding it to app.draw would rescale the floating panels
                // and overwrite their last visible geometry.
                const bool minimized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0;
                if(minimized || !cw::WindowFileDrops::hasUsableGeometry(width,height,pixelWidth,pixelHeight)){
                    app.cancelKeyboardAudition();
                    if(input.focusLost){
                        // There is no GUI frame to cancel the previous input
                        // session. Close it before processing deferred focus.
                        gui.cancelPointerCapture();
                        focusLostWithoutFrame=true;
                        if(textOwner){
                            SDL_ClearComposition(window);
                            SDL_StopTextInput(window);
                            textOwner=0;
                        }
                        input.composition.clear();
                    }
                    app.tick();
                    done=app.closeApproved();
                    redraw=false;
                    restartFrames.frameCompleted(Clock::now());
                    continue;
                }
                const cw::gui::Viewport viewport(pixelWidth,pixelHeight,float(width),float(height),SDL_GetWindowDisplayScale(window));
                // Keep platform input in window coordinates between event batches.
                const auto frame = chrome.layout(viewport);
                auto logicalInput = input;
                logicalInput.focusLost=std::exchange(focusLostWithoutFrame,false) || logicalInput.focusLost;
                logicalInput.drops = fileDrops.take(width,height,pixelWidth,pixelHeight);
                logicalInput.mouse = frame.local(viewport.fromWindow(input.mouse));
                if(input.leftPressPosition)logicalInput.leftPressPosition=frame.local(viewport.fromWindow(*input.leftPressPosition));
                for (auto &drop : logicalInput.drops)
                    drop.point = frame.local(viewport.fromWindow(drop.point));
                const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                gui.beginFrame(logicalInput, frame.width / viewport.scale, frame.height / viewport.scale, seconds);
                app.draw(gui);
                gui.endFrame();
#ifdef _WIN32
                if(gui.modalOpen()){
                    if(!modalPluginWindows)modalPluginWindows=std::make_unique<cw::ModalPluginWindows>(
                        cw::ModalPluginWindows::Mode::InAppDialog);
                }else modalPluginWindows.reset();
#endif
                if (app.closeApproved()) done = true;
                if (gui.cursor() != shownCursor) {
                    auto &cursor = cursors[std::size_t(gui.cursor())];
                    if (!cursor && gui.cursor() == cw::gui::Cursor::Hand) cursor = createGrabCursor();
                    if (!cursor) cursor = SDL_CreateSystemCursor(systemCursor(gui.cursor()));
                    if (cursor && SDL_SetCursor(cursor)) shownCursor = gui.cursor();
                }
                // A hovered caption button can repaint without rerasterizing the workspace.
                const auto nextTitle = app.windowTitle();
                const auto frameHash = chrome.record(viewport, frame, gui.font(), gui.theme(), nextTitle,
                                                    viewport.fromWindow(input.mouse));
                const auto hash = gui.contentHash();
                const bool resize = surface.width != frame.width || surface.height != frame.height;
                const bool repaint = hash != lastHash || resize || lastScale != viewport.scale;
                if (repaint) {
                    lastHash = hash;
                    lastScale = viewport.scale;
                    if (resize) surface.resize(frame.width, frame.height);
                    rasterizer.render(surface, gui.drawOrder(), viewport.scale, gui.theme().desktop);
                }
                if (repaint || frameHash != lastFrameHash) {
                    lastFrameHash = frameHash;
                    presenter.present(chrome.enabled() ? chrome.compose(surface, viewport, frame) : surface);
                }
                const auto wantedTextOwner=SDL_GetKeyboardFocus()==window?gui.textEntryOwner():0;
                if(textOwner!=wantedTextOwner || (input.focusLost && textOwner)){
                    if(textOwner)SDL_ClearComposition(window);
                    input.composition.clear();
                    if(!wantedTextOwner)SDL_StopTextInput(window);
                    else if(!textOwner)SDL_StartTextInput(window);
                    textOwner=wantedTextOwner;
                }
                if (textOwner) {
                    const auto logicalRect=gui.textEntryRect();
                    const auto r = viewport.toWindow(frame.outer(logicalRect));
                    const SDL_Rect area{int(r.x), int(r.y), int(r.w), int(r.h)};
                    const auto caret=viewport.toWindow(frame.outer({logicalRect.x+gui.textEntryCursor(),logicalRect.y,0,0}));
                    SDL_SetTextInputArea(window, &area, int(caret.x)-area.x);
                }
                if (nextTitle != title) {title = nextTitle;SDL_SetWindowTitle(window, title.c_str());}
                // Settle one more frame after input so hover and release states are drawn.
                redraw = deferredFocus.has_value() || gui.hasInput() || gui.redrawDelay() <= 0;
                restartFrames.frameCompleted(Clock::now());
            }
            for (auto *cursor : cursors)
                if (cursor) SDL_DestroyCursor(cursor);
        }
        SDL_StopTextInput(window);
#ifdef _WIN32
        cw::setApplicationWindowOwner(nullptr);
#endif
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "Centweave: " << e.what() << "\n";
        return 1;
    }
}

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    const auto wide = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wide) return 1;
    struct CommandLineStorage { LPWSTR *args; ~CommandLineStorage() { LocalFree(args); } } storage{wide};
    bool console = false;
    std::vector<std::string> arguments;
    arguments.reserve(argc);
    for (int i = 0; i < argc; ++i) {
        if (i && std::wstring_view(wide[i]) == L"--console") {
            console = true;
            continue;
        }
        arguments.push_back(cw::pathToUtf8(std::filesystem::path(wide[i])));
    }
    if (console && AllocConsole()) {
        std::freopen("CONIN$", "r", stdin);
        std::freopen("CONOUT$", "w", stdout);
        std::freopen("CONOUT$", "w", stderr);
    }
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for (auto &argument : arguments) argv.push_back(argument.data());
    argv.push_back(nullptr);
    return runApp(int(arguments.size()), argv.data());
}
#else
int main(int argc, char **argv) {
    return runApp(argc, argv);
}
#endif
