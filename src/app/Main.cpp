#include "plugins/RemoteInstrument.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/PluginWorker.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "../../tests/UiSmoke.h"
#include "../../tests/RecordingCrashFixture.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "plugins/PluginHost.h"
#include "project/ProjectIO.h"
#include "ui/AppShell.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#include <chrono>
#include <cstring>
#include <fstream>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>
#include <iostream>
#include <nlohmann/json.hpp>
#include <thread>
#include <vector>
int runApp(int argc, char **argv) {
    try {
        auto base = std::filesystem::absolute(cw::pathFromUtf8(argv[0])).parent_path();
        if(argc>2 && std::strcmp(argv[1],"--recording-crash-fixture")==0)return cw::recordingCrashFixture(cw::pathFromUtf8(argv[2]));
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
                auto plugin=cw::makePlugin(cw::pathFromUtf8(argv[2]),48000,0,{});
                report["pitchSupport"]=plugin->pitchSupport();report["outputs"]=nlohmann::json::array();
                for(const auto &port:plugin->outputBusInfo())report["outputs"].push_back({{"id",port.id},{"name",port.name},{"channels",port.channels},{"main",port.main},{"stableId",port.stableId}});
                report["latencyFrames"]=plugin->latencyFrames();report["parameterCount"]=plugin->parameters().size();
                report["parameters"]=nlohmann::json::array();for(const auto &parameter:plugin->parameters())report["parameters"].push_back({{"id",parameter.id},{"name",parameter.name},{"value",parameter.value}});
                plugin->setOfflineRender(true);plugin->setTransport(120,0,4,4,true,false,0,4);
                const int key=argc>4?std::stoi(argv[4]):69;
                if(key<0 || key>127)throw std::runtime_error("Probe key must be 0..127");
                report["noteKey"]=key;const double frequency=440*std::exp2((key-69)/12.);
                for(int arg=5;arg<argc;++arg)if(std::strcmp(argv[arg],"--parameter")==0){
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
                const auto parameters=plugin->parameters();const auto state=plugin->saveState();report["stateBytes"]=state.size();
                report["noteHz"]=frequency;report["noteAccepted"]=plugin->noteOn(1,frequency,.8);
                const bool sineInput=std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--sine-input")==0;});
                report["inputSignal"]=sineInput ? "440 Hz stereo sine, amplitude 0.1" : "silence";
                std::array<float,512> audio{},busAudio{},inputAudio{};double peak=0;std::vector<double> busPeaks(plugin->outputBusCount(),0);
                std::vector<float> referenceAudio;referenceAudio.reserve(128*512);
                for(int block=0;block<128;++block){
                    if(sineInput){for(int frame=0;frame<256;++frame){const float value=float(.1*std::sin(2*3.141592653589793*440*(block*256+frame)/48000.));inputAudio[frame*2]=inputAudio[frame*2+1]=value;}plugin->setAudioInput(inputAudio.data());}
                    plugin->setEventProjectFrame(block*256);plugin->render(audio.data(),256);
                    if(plugin->takeProcessingError() || plugin->takeRestartRequest())throw std::runtime_error("Plugin processing failed or requested reconfiguration during probe");
                    referenceAudio.insert(referenceAudio.end(),audio.begin(),audio.end());
                    for(float value:audio){if(!std::isfinite(value))throw std::runtime_error("Nonfinite plugin audio");peak=std::max(peak,std::abs(double(value)));}
                    for(std::size_t bus=0;bus<busPeaks.size();++bus){if(!plugin->copyOutputBus(bus,busAudio.data(),256))throw std::runtime_error("Output bus unavailable");for(float value:busAudio){if(!std::isfinite(value))throw std::runtime_error("Nonfinite bus audio");busPeaks[bus]=std::max(busPeaks[bus],std::abs(double(value)));}}
                }
                plugin->noteOff(1);plugin->silence();plugin->mainThreadTick();
                report["peak"]=peak;report["busPeaks"]=busPeaks;report["audible"]=peak>1e-8;
                const bool projectSnapshot=std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--project-state-roundtrip")==0;});
                report["stateRestoreMode"]=projectSnapshot ? "project native state plus parameter snapshot" : "native state only";
                auto restored=cw::makePlugin(cw::pathFromUtf8(argv[2]),48000,0,{});
                if(projectSnapshot)cw::restorePluginState(*restored,cw::capturePluginState(*plugin));else restored->loadState(state);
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
                report["ok"]=true;
            }catch(const std::exception &e){report["error"]=e.what();}
            std::ofstream file(cw::pathFromUtf8(argv[3]));if(!file)throw std::runtime_error("Cannot write plugin probe report");file<<report.dump(2);
            return report["ok"].get<bool>()?0:1;
        }
        if (argc > 3 && std::strcmp(argv[1], "--scan-plugin") == 0) {
            nlohmann::json report;
            try {
                auto plugin = cw::makePlugin(cw::pathFromUtf8(argv[2]), 48000, 0, {});
                report = {{"ok", true},
                          {"pitchSupport", plugin->pitchSupport()},
                          {"parameters", plugin->parameters().size()}};
            } catch (const std::exception &e) {
                report = {{"ok", false}, {"error", e.what()}};
            }
            std::ofstream file(cw::pathFromUtf8(argv[3]));
            file << report.dump(2);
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
        if(argc>1 && std::strcmp(argv[1],"--plugin-device-stop-smoke-test")==0){
            auto fixture=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
            auto document=cw::demoDocument();document.channels[0].kind="clap";document.channels[0].asset=cw::pathToUtf8(fixture);
            cw::AudioEngine engine;cw::MiniaudioBackend device(engine);
            engine.prepare(document,base,device.sampleRate());
            auto module=GetModuleHandleW(fixture.c_str());
            auto count=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_lifecycle"));
            if(!count)throw std::runtime_error("CLAP lifecycle fixture unavailable");
            const auto wrong=count(3);float peak=0;
            for(int cycle=0;cycle<2;++cycle){
                const auto before=engine.position();device.start();
                for(int i=0;i<4;++i){std::this_thread::sleep_for(std::chrono::milliseconds(40));peak=std::max(peak,engine.peak());}
                if(!device.stop())throw std::runtime_error("Audio-thread stop handshake timed out");
                if(engine.position()<=before || count(3)!=wrong)throw std::runtime_error("CLAP stopped on wrong thread or failed resume");
            }
            if(peak<=1e-5)throw std::runtime_error("CLAP device output silent");
            std::cout<<"CLAP WASAPI stop/resume PASS: wrong-thread stop delta 0, peak "<<peak<<"\n";return 0;
        }
        if (argc > 1 && std::strcmp(argv[1], "--device-settings-smoke-test") == 0) {
            auto outputs = cw::MiniaudioBackend::outputs();
            if (outputs.empty())
                throw std::runtime_error("No WASAPI output endpoints");
            cw::AudioEngine engine;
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
            cw::AudioEngine engine;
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
            cw::AudioEngine engine;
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
        if (argc > 2 && std::strcmp(argv[1], "--midi-open-smoke-test") == 0) {
            cw::WinMidiInput input(static_cast<unsigned>(std::stoul(argv[2])));
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            unsigned messages = 0;
            while (input.pop())
                ++messages;
            if (input.takeFailure())
                throw std::runtime_error("MIDI driver callback error");
            std::cout << "WinMM open/start/receive/close: input " << argv[2] << ", messages "
                      << messages << "; physical note input remains unverified\n";
            return 0;
        }
        if (argc > 1 && std::strcmp(argv[1], "--midi-device-smoke-test") == 0) {
            auto devices = cw::WinMidiInput::devices();
            std::cout << "WinMM MIDI inputs: " << devices.size() << "\n";
            for (const auto &device : devices)
                std::cout << device.id << ": " << device.name << "\n";
            try {
                cw::WinMidiInput invalid(0xfffffffeu);
                throw std::runtime_error("Invalid MIDI device accepted");
            } catch (const std::exception &e) {
                if (std::string(e.what()).find("MIDI input:") != 0)
                    throw;
            }
            std::cout << "Invalid MIDI endpoint rejection PASS\n";
            return 0;
        }
        bool quantizeEdit = argc > 1 && std::strcmp(argv[1], "--quantize-smoke-test") == 0;
        bool midiRecordEdit = argc > 1 && std::strcmp(argv[1], "--midi-recording-smoke-test") == 0;
        bool midiEdit = argc > 1 && std::strcmp(argv[1], "--midi-smoke-test") == 0;
        bool kbmEdit = argc > 1 && std::strcmp(argv[1], "--kbm-smoke-test") == 0;
        bool recordingEdit = argc > 1 && std::strcmp(argv[1], "--recording-smoke-test") == 0;
        bool audioSettingsEdit =
            argc > 1 && std::strcmp(argv[1], "--audio-settings-smoke-test") == 0;
        bool projectActionsEdit =
            argc > 1 && std::strcmp(argv[1], "--project-actions-smoke-test") == 0;
        bool tempoEdit = argc > 1 && std::strcmp(argv[1], "--tempo-smoke-test") == 0;
        bool partEdit = argc > 1 && std::strcmp(argv[1], "--part-smoke-test") == 0;
        bool automation = argc > 1 && std::strcmp(argv[1], "--automation-smoke-test") == 0;
        bool rollEdit = argc > 1 && std::strcmp(argv[1], "--roll-edit-smoke-test") == 0;
        bool arrangement = argc > 1 && std::strcmp(argv[1], "--playlist-smoke-test") == 0;
        bool interaction = argc > 2 && std::strcmp(argv[1], "--interaction-smoke-test") == 0;
        const bool rollPerformance=argc>2 && std::strcmp(argv[1],"--roll-performance-test")==0;
        const bool rollEditBenchmark=rollPerformance && std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--edit-benchmark")==0;});
        std::vector<double> rollEditTimes;
        std::vector<double> rollDrawTimes;
        bool smoke = rollPerformance || quantizeEdit || midiRecordEdit || midiEdit || kbmEdit || recordingEdit ||
                     audioSettingsEdit || projectActionsEdit || tempoEdit || partEdit ||
                     automation || rollEdit || arrangement || interaction ||
                     (argc > 1 && std::strcmp(argv[1], "--smoke-test") == 0);
        if (!SDL_Init(SDL_INIT_VIDEO))
            throw std::runtime_error(SDL_GetError());
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        auto *window =
            SDL_CreateWindow("Centweave · 音织 | Beyond the Twelve Notes", 1440, 900,
                             SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                                 SDL_WINDOW_HIGH_PIXEL_DENSITY | (smoke ? SDL_WINDOW_HIDDEN : 0));
        if (!window)
            throw std::runtime_error(SDL_GetError());
        auto context = SDL_GL_CreateContext(window);
        if (!context)
            throw std::runtime_error(SDL_GetError());
        SDL_GL_MakeCurrent(window, context);
        SDL_GL_SetSwapInterval(1);
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        auto &io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        io.IniFilename = nullptr;
        auto *prefs = SDL_GetPrefPath("BingAlpha", "Centweave");
        std::filesystem::path user = prefs ? cw::pathFromUtf8(prefs) : base / "user-data";
        if (smoke)
            user = base / "smoke-data";
        if (quantizeEdit)
            user = base / "smoke-quantize";
        if (midiRecordEdit)
            user = base / "smoke-midi-recording";
        if (midiEdit)
            user = base / "smoke-midi";
        if (kbmEdit)
            user = base / "smoke-kbm";
        if (recordingEdit)
            user = base / "smoke-recording";
        if (audioSettingsEdit)
            user = base / "smoke-audio-settings";
        auto font = base / "resources/fonts/CentweaveSansSC-Regular.ttf";
        if (std::filesystem::exists(font))
            io.Fonts->AddFontFromFileTTF(cw::pathToUtf8(font).c_str(), 16.0f);
        ImGui::StyleColorsDark();
        auto &style = ImGui::GetStyle();
        style.WindowRounding = 5;
        style.FrameRounding = 4;
        style.Colors[ImGuiCol_WindowBg] = ImVec4(.075f, .095f, .135f, 1);
        style.Colors[ImGuiCol_Button] = ImVec4(.16f, .28f, .32f, 1);
        style.Colors[ImGuiCol_CheckMark] = ImVec4(.39f, .88f, .75f, 1);
        style.Colors[ImGuiCol_Header] = ImVec4(.27f, .29f, .48f, 1);
        ImGui_ImplSDL3_InitForOpenGL(window, context);
        ImGui_ImplOpenGL3_Init("#version 330");
        {
            cw::AppShell app(base, user, !smoke);
            auto language = app.language();
            bool light = app.lightTheme(), overrideUi = false;
            for (int i = 1; i + 1 < argc; ++i) {
                if (std::strcmp(argv[i], "--language") == 0) {
                    language = std::strcmp(argv[++i], "en") == 0 ? cw::Language::English
                                                                 : cw::Language::Chinese;
                    overrideUi = true;
                } else if (std::strcmp(argv[i], "--theme") == 0) {
                    light = std::strcmp(argv[++i], "dark") != 0;
                    overrideUi = true;
                }
            }
            if (overrideUi)
                app.configureUi(language, light, !smoke);
            if(rollPerformance)cw::UiSmoke::largeRoll(app,std::none_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--uncached-labels")==0;}),std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--mixer-visible-benchmark")==0;}));
            if (arrangement)
                cw::UiSmoke::arrangementDemo(app);
            if (tempoEdit)
                cw::UiSmoke::tempoDemo(app);
            if (partEdit)
                cw::UiSmoke::partDemo(app);
            if (automation)
                cw::UiSmoke::automationDemo(app);
            bool done = false;
            int frames = 0;
            cw::UiSmoke interactionSmoke;
            while (!done) {
                SDL_Event event;
                while (SDL_PollEvent(&event)) {
                    ImGui_ImplSDL3_ProcessEvent(&event);
                    if (event.type == SDL_EVENT_DROP_FILE)
                        app.dropFile(event.drop.data, event.drop.x, event.drop.y);
                    if (event.type == SDL_EVENT_QUIT ||
                        (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window)))
                        app.requestClose();
                }
                if (quantizeEdit)
                    interactionSmoke.quantizeInput(app, frames);
                if (midiRecordEdit)
                    interactionSmoke.midiRecordingInput(app, frames);
                if (midiEdit)
                    interactionSmoke.midiInput(app, frames);
                if (kbmEdit)
                    interactionSmoke.kbmInput(app, frames);
                if (recordingEdit)
                    interactionSmoke.recordingInput(app, frames);
                if (audioSettingsEdit)
                    interactionSmoke.audioSettingsInput(app, frames);
                if (projectActionsEdit)
                    interactionSmoke.projectActionsInput(app, frames);
                if (tempoEdit)
                    interactionSmoke.tempoInput(app, frames);
                if (partEdit)
                    interactionSmoke.partInput(app, frames);
                if (automation)
                    interactionSmoke.automationInput(app, frames);
                if (arrangement)
                    interactionSmoke.arrangementInput(app, frames);
                if (rollEdit)
                    interactionSmoke.rollEditInput(app, frames);
                if (interaction)
                    interactionSmoke.input(app, frames, cw::pathFromUtf8(argv[2]));
                if(rollEditBenchmark)interactionSmoke.largeRollInput(app,frames,std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--multi-edit-benchmark")==0;}));
                if(quantizeEdit && frames==128) SDL_SetWindowSize(window,900,900);
                if(quantizeEdit && frames==135) SDL_SetWindowSize(window,1440,900);
                ImGui_ImplOpenGL3_NewFrame();
                ImGui_ImplSDL3_NewFrame();
                ImGui::NewFrame();
                const auto drawStart=std::chrono::steady_clock::now();
                app.draw();
                if(audioSettingsEdit)interactionSmoke.isolatedControlsPanel(app,frames);
                if(rollPerformance && frames>=10){const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-drawStart).count();if(rollEditBenchmark && frames>=20 && frames<=26)rollEditTimes.push_back(ms);else rollDrawTimes.push_back(ms);}
                if (app.closeApproved()) done = true;
                if (interaction)
                    interactionSmoke.output(app, frames, cw::pathFromUtf8(argv[2]));
                ImGui::Render();
                int width, height;
                SDL_GetWindowSizeInPixels(window, &width, &height);
                glViewport(0, 0, width, height);
                if (app.lightTheme())
                    glClearColor(.90f, .92f, .96f, 1);
                else
                    glClearColor(.05f, .065f, .09f, 1);
                glClear(GL_COLOR_BUFFER_BIT);
                ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
                if (smoke && (frames == (midiRecordEdit       ? 8
                                         : kbmEdit            ? 6
                                         : recordingEdit      ? 8
                                         : projectActionsEdit ? 12
                                         : tempoEdit          ? 7
                                                              : 5) ||
                              (projectActionsEdit && frames==164) || (audioSettingsEdit && (frames==22 || frames==25 || frames==29)) || (midiRecordEdit && (frames == 24 || frames==39 || frames==58)) || (recordingEdit && (frames == 30 || frames == 69 || frames == 124 || frames == 187 || frames == 198 || frames == 224 || frames == 237 || frames == 261 || frames == 284)) || (kbmEdit && frames == 47) || (automation && frames == 47) || (quantizeEdit && frames == 133) || (interaction && (frames==62 || frames==77 || frames==91 || frames==100 || frames==111 || frames==145 || frames==160 || frames==182 || frames==199)))) {
                    std::vector<unsigned char> pixels(size_t(width) * height * 3);
                    glPixelStorei(GL_PACK_ALIGNMENT, 1);
                    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
                    auto screenshot = std::string(quantizeEdit         ? "gui-quantize-"
                                                  : midiRecordEdit     ? (frames==58?"gui-background-playback-":frames==39?"gui-midi-loop-recording-":"gui-midi-recording-")
                                                  : midiEdit           ? "gui-midi-"
                                                  : kbmEdit            ? "gui-kbm-"
                                                  : recordingEdit      ? (frames==198?"gui-recording-postroll-":frames==284?"gui-punch-range-":frames==224?"gui-punch-setup-":frames==237?"gui-punch-waiting-":frames==261?"gui-punch-active-":frames==187?"gui-recording-latency-":frames==124?"gui-input-monitor-":frames==69?"gui-recording-recovery-":"gui-recording-")
                                                  : audioSettingsEdit  ? (frames==25?"gui-isolated-live-controls-active-":frames==22?"gui-isolated-live-controls-ready-":frames>=20?"gui-isolated-live-controls-result-":"gui-audio-settings-")
                                                  : projectActionsEdit ? (frames==164?"gui-export-mastering-":"gui-project-actions-")
                                                  : tempoEdit          ? "gui-tempo-"
                                                  : partEdit           ? "gui-part-"
                                                  : automation         ? "gui-automation-"
                                                  : rollEdit           ? "gui-roll-edit-"
                                                  : arrangement        ? "gui-playlist-"
                                                  : interaction        ? (frames==199?"gui-streaming-":"gui-interaction-")
                                                                       : "gui-smoke-") +
                                      (app.language() == cw::Language::English ? "en" : "zh") +
                                      (app.lightTheme() ? "-light.ppm" : "-dark.ppm");
                    std::ofstream image(base / screenshot, std::ios::binary);
                    image << "P6\n" << width << " " << height << "\n255\n";
                    for (int row = height - 1; row >= 0; --row)
                        image.write(
                            reinterpret_cast<char *>(pixels.data() + size_t(row) * width * 3),
                            size_t(width) * 3);
                }
                SDL_GL_SwapWindow(window);
                if (smoke && ++frames >= (rollPerformance ? 130 : quantizeEdit            ? 293
                                          : projectActionsEdit    ? 174
                                          : tempoEdit             ? 22
                                          : midiRecordEdit        ? 92
                                          : automation            ? 130
                                          : kbmEdit               ? 65
                                          : midiEdit              ? 14
                                          : recordingEdit         ? 316
                                          : audioSettingsEdit     ? 43
                                          : interaction           ? 204
                                          : (audioSettingsEdit || projectActionsEdit || rollEdit ||
                                             arrangement)
                                              ? 14
                                              : 8))
                    done = true;
            }
        }
        if(rollPerformance){
            std::sort(rollDrawTimes.begin(),rollDrawTimes.end());
            if(rollDrawTimes.empty())throw std::runtime_error("No roll benchmark samples");
            nlohmann::json report={{"totalNotes",100000},{"fixtureVisibleNotes",5000},{"noteWidthPixels",25},{"labelCacheEnabled",std::none_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--uncached-labels")==0;})},{"samples",rollDrawTimes.size()},{"cpuDrawP50Ms",rollDrawTimes[rollDrawTimes.size()/2]},{"cpuDrawP95Ms",rollDrawTimes[std::size_t(.95*(rollDrawTimes.size()-1))]},{"cpuDrawMaxMs",rollDrawTimes.back()},{"scope","AppShell draw CPU only; excludes OpenGL rendering, presentation and device audio"}};
            report["editVerified"]=rollEditBenchmark;
            report["mixerVisible"]=std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--mixer-visible-benchmark")==0;});
            report["selectedNotes"]=rollEditBenchmark ? (std::any_of(argv,argv+argc,[](const char *arg){return std::strcmp(arg,"--multi-edit-benchmark")==0;}) ? 1000 : 1) : 0;
            if(!rollEditTimes.empty()){report["editDrawTimesMs"]=rollEditTimes;report["editDrawMaxMs"]=*std::max_element(rollEditTimes.begin(),rollEditTimes.end());}
            std::ofstream file(cw::pathFromUtf8(argv[2]));if(!file)throw std::runtime_error("Cannot write roll benchmark report");file<<report.dump(2);std::cout<<report.dump()<<"\n";
        }
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        SDL_GL_DestroyContext(context);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "Centweave: " << e.what() << "\n";
        return 1;
    }
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wide) {
    std::vector<std::string> arguments;
    arguments.reserve(argc);
    for (int i = 0; i < argc; ++i)
        arguments.push_back(cw::pathToUtf8(std::filesystem::path(wide[i])));
    std::vector<char *> argv;
    argv.reserve(argc);
    for (auto &argument : arguments)
        argv.push_back(argument.data());
    return runApp(argc, argv.data());
}
#else
int main(int argc, char **argv) {
    return runApp(argc, argv);
}
#endif
