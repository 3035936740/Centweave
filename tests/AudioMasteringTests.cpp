// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/AudioMastering.h"
#include "project/Export.h"
#include "plugins/MainThreadTasks.h"
#include "engine/AudioEngine.h"
#include "core/AdditiveSettings.h"
#include "instruments/sampler/SampleAsset.h"
#include "core/Paths.h"
#include "core/AssetLibrary.h"
#include "platform/Process.h"
#include "core/Localization.h"
#include <sndfile.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <thread>
#include <vector>
using namespace cw;
namespace {
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
void near(double actual,double expected,double tolerance,const char *message){check(std::abs(actual-expected)<=tolerance,message);}
SNDFILE *open(const std::filesystem::path &path,int mode,SF_INFO &info){auto *file=sf_wchar_open(path.c_str(),mode,&info);check(file!=nullptr,"Fixture file open failed");return file;}
void write(const std::filesystem::path &path,const std::vector<float> &data,int rate=48000){SF_INFO info{};info.channels=2;info.samplerate=rate;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=open(path,SFM_WRITE,info);const auto frames=sf_writef_float(file,data.data(),data.size()/2);check(sf_close(file)==0 && frames==data.size()/2,"Fixture file write failed");}
std::vector<float> read(const std::filesystem::path &path,int *format=nullptr){SF_INFO info{};auto *file=open(path,SFM_READ,info);if(format)*format=info.format&SF_FORMAT_SUBMASK;std::vector<float> data(std::size_t(info.frames)*info.channels);const auto frames=sf_readf_float(file,data.data(),info.frames);check(sf_close(file)==0 && frames==info.frames,"Fixture file read failed");return data;}
std::vector<float> sine(std::size_t frames,double amplitude,double hz=1000,double phase=0){std::vector<float> data(frames*2);for(std::size_t i=0;i<frames;++i)data[2*i]=data[2*i+1]=float(amplitude*std::sin(i*2*std::numbers::pi*hz/48000+phase));return data;}
template<class F> void rejects(F run,const char *message){bool caught=false;try{run();}catch(const std::exception &){caught=true;}check(caught,message);}
}
int main(int argc,char **argv){
    if(argc!=2)return 2;const auto directory=std::filesystem::absolute(pathFromUtf8(argv[1]))/newId();std::filesystem::create_directories(directory);unsigned passed=0,failed=0;
    auto test=[&](const char *name,auto run){try{run();++passed;std::cout<<"PASS "<<name<<'\n';}catch(const std::exception &error){++failed;std::cerr<<"FAIL "<<name<<": "<<error.what()<<'\n';}};
    const auto calibration=directory/"stereo-1khz-minus23.wav",silent=directory/"silence.wav";
    test("Export controls retain real Chinese UTF-8 translations",[&]{
        check(std::string(localized("Loudness and dither",Language::Chinese))=="响度与抖动","Chinese export header was lost during source encoding");
        check(std::string(localized("True-peak ceiling (dBTP)",Language::Chinese))=="真峰值上限（dBTP）","Chinese true-peak label missing");
    });
    write(calibration,sine(96000,std::pow(10.,-23./20.)));write(silent,std::vector<float>(192000,0));
    const auto sampleScore=[&]{
        Document d;
        d.channels[0].kind="sampler";
        d.channels[0].asset=pathToUtf8(calibration);
        d.channels[0].mixer=1;
        d.patterns[0].notes={{newId(),Beat{},Beat(1),Pitch{},1,d.channels[0].id}};
        d.clips[0].length=Beat(2);
        d.automation={{newId(),"","fader:1:pan",true,false,{{newId(),Beat{},-.7},{newId(),Beat(1),.6}}}};
        return d;
    };
    for(const bool master:{false,true})test(master?"Bypass automated master effects":"Bypass automated insert effects",[&]{
        auto d=sampleScore();
        const std::string prefix=master?"master":"insert";
        const auto bus=master?0:1;
        d.mixer[bus].delayMix=.8;
        d.mixer[bus].delayMs=120;
        d.mixer[1-bus].eqEnabled=true;
        d.mixer[1-bus].eq[1].gainDb=-9;
        const auto render=[&](std::string name,bool enabled){
            const auto path=directory/(prefix+"-"+name+".wav");
            ExportOptions options;
            options.tailSeconds=0;
            options.masterEffects=!master || enabled;
            options.insertEffects=master || enabled;
            exportProject(d,directory,path,nullptr,options);
            return read(path);
        };
        const auto dry=render("reference",true);
        d.automation.push_back({newId(),"","builtin-fx:"+std::to_string(bus)+":delay-enabled",true,true,
                                {{newId(),Beat{},1},{newId(),Beat(3),1}}});
        const auto before=d;
        const auto wet=render("on",true);
        const auto bypassed=render("off",false);
        check(d==before,"Export altered effect automation");
        check(wet.size()==144000 && bypassed.size()==wet.size(),"Bypass changed the automation-defined end");
        check(!std::equal(dry.begin(),dry.end(),wet.begin()),"Delay fixture did not affect audio");
        check(std::equal(dry.begin(),dry.end(),bypassed.begin()),"Automation re-enabled an excluded effect");
    });
    test("Realtime transport keeps the same four-second release as automatic WAV export",[&]{
        auto d=sampleScore();
        d.channels[0].kind="additive";
        d.channels[0].asset.clear();
        AdditiveSettings patch;
        patch.partials.front().release=4;
        d.channels[0].pluginState=writeAdditiveSettings(patch);
        d.clips[0].length=Beat(1);
        const auto path=directory/"long-release.wav";
        ExportOptions options;
        options.automaticTail=true;
        options.tailSeconds=0;
        exportProject(d,directory,path,nullptr,options);
        const auto wav=read(path);
        const auto engine=std::make_unique<AudioEngine>();
        engine->prepare(d,directory,48000,false);
        engine->setLoop(false);
        std::array<float,512> block{};
        std::size_t frames=0;
        while(!engine->finished() && frames<6*48000){
            engine->process(block.data(),256);
            if(frames==2*48000)engine->updateMix(d);
            for(std::size_t i=0;i<block.size() && 2*frames+i<wav.size();++i)
                near(block[i],wav[2*frames+i],1.e-6,"Release differs during playback");
            frames+=256;
        }
        check(engine->finished(),"Transport never finished after release");
        constexpr auto late=4*48000;
        check(wav.size()>2*late+512 && std::any_of(wav.begin()+2*late,wav.begin()+2*late+512,
              [](float x){return std::abs(x)>.001f;}),"Fixture has no audible late release");
        check(frames>=48000*4+24000,"Playback stopped with audible sound remaining in the WAV");
    });
    test("WAVE Vorbis preview, seeking and export match the original stream",[&]{
        std::array<wchar_t,32768> encoder{};
        if(_wsearchenv_s(L"ffmpeg.exe",L"PATH",encoder.data(),encoder.size()) || !encoder[0]){
            std::cout<<"SKIP WAVE Vorbis: FFmpeg unavailable\n";return;
        }
        auto score=sampleScore();
        ExportOptions options;
        options.tailSeconds=0;
        const auto ogg=directory/"original.ogg";
        exportProject(score,directory,ogg,nullptr,options);
        check(SampleAsset::inspect(ogg).frames==48000,"Short Ogg lost frames on reimport");
        const auto tiny=directory/"tiny.ogg";
        auto range=options;
        range.toBeat=.01;
        exportProject(score,directory,tiny,nullptr,range);
        check(SampleAsset::inspect(tiny).frames==240,"Five-millisecond Ogg lost its duration");
        std::ifstream in(ogg,std::ios::binary);
        std::string stream{std::istreambuf_iterator<char>(in),{}};
        check(stream.starts_with("OggS"),"Missing Vorbis fixture");
        // A non-audio logical stream precedes the Vorbis pages. An odd-size
        // RIFF chunk also checks word alignment before the audio data.
        std::string other(29,'\0');
        other.replace(0,4,"OggS");
        other[5]=6;
        other[14]=char(~stream[14]);
        other[26]=other[27]=1;
        stream=other+stream;
        const auto le32=[](std::uint32_t value){
            std::string bytes;
            for(int i=0;i<4;++i)bytes.push_back(char(value>>(8*i)));
            return bytes;
        };
        const auto writeWrapped=[&](std::string name,std::string payload){
            std::string wave="WAVEfmt "+le32(16)+le32(0x0002674f)+le32(48000)+le32(0)+le32(1);
            wave+="JUNK"+le32(1)+std::string(2,'\0');
            wave+="data"+le32(std::uint32_t(payload.size()))+payload;
            if(wave.size()%2)wave.push_back(0);
            const auto path=directory/name;
            std::ofstream(path,std::ios::binary)<<"RIFF"<<le32(std::uint32_t(wave.size()))<<wave;
            return path;
        };
        const auto wrapped=writeWrapped("wrapped.wav",stream);
        const auto audio=SampleAsset::load(wrapped);
        check(audio.sampleRate==48000 && audio.frames()==48000,"WAVE Vorbis duration changed");
        check(SampleAsset::waveform(wrapped,128,nullptr,1024,4096)==SampleAsset::waveform(ogg,128,nullptr,1024,4096),
              "WAVE Vorbis waveform seek changed");
        const auto render=[&](const auto &source,const auto &output){
            score.channels[0].asset=pathToUtf8(source);
            exportProject(score,directory,directory/output,nullptr,options);
            return read(directory/output);
        };
        check(render(wrapped,"wrapped-out.wav")==render(ogg,"original-out.wav"),"WAVE Vorbis render changed");
        const auto broken=writeWrapped("truncated.wav",stream.substr(0,stream.size()-25));
        rejects([&]{SampleAsset::inspect(broken);},"Truncated Ogg page accepted");
    });
    test("WavPack browser and playback preserve stereo samples",[&]{
        const auto encoder=findExecutable("ffmpeg");
        if(encoder.empty()){
            std::cout<<"SKIP WavPack import: FFmpeg unavailable\n";
            return;
        }
        const auto path=directory/"stereo.WV";
        const auto result=runProcess(encoder,{"-nostdin","-v","error","-i",pathToUtf8(calibration),
            "-c:a","wavpack",pathToUtf8(path)},10000,nullptr);
        check(result.started && !result.timedOut && !result.exitCode,"WavPack fixture encoding failed");
        check(assetKind(path)=="sampler","Browser rejected WavPack");
        const auto decoded=SampleAsset::load(path);
        check(decoded.sampleRate==48000 && decoded.stereo==read(calibration),"WavPack changed PCM data");
    });
    test("M4A export preserves sample boundaries on reimport",[&]{
        if(findExecutable("ffmpeg").empty() || findExecutable("ffprobe").empty()){
            std::cout<<"SKIP M4A round trip: FFmpeg or FFprobe unavailable\n";
            return;
        }
        auto d=sampleScore();
        for(const int rate:{44100,48000}){
            for(const int frames:{239,10001,48000}){
                ExportOptions options;
                options.sampleRate=rate;
                options.audioChannels=rate==44100?1:2;
                options.toBeat=2.*frames/rate;
                const auto path=directory/(std::to_string(rate)+"-"+std::to_string(frames)+".M4A");
                exportProject(d,directory,path,nullptr,options);
                const auto info=SampleAsset::inspect(path);
                check(info.frames==std::uint64_t(frames) && info.sampleRate==rate &&
                      info.channels==int(options.audioChannels),"AAC padding or container rounding changed length or channels");
                check(assetKind(path)=="sampler","Asset browser rejected M4A");
                const auto wave=SampleAsset::waveform(path,32);
                check(*std::max_element(wave.begin(),wave.end())>.001f,"M4A preview is silent");
                check(SampleAsset::load(path).frames()==info.frames,"M4A length changed on cached read");
            }
        }
    });
    test("WAV cancellation during final plugin maintenance",[&]{
        const auto d=sampleScore();
        const auto output=directory/"cancel-at-end.wav";
        MainThreadTasks tasks;
        std::atomic<float> progress{0};
        std::atomic<bool> cancel{false};
        ExportOptions options;
        options.tailSeconds=0;
        options.mainThreadTasks=&tasks;
        options.progress=&progress;
        auto worker=std::async(std::launch::async,[&]{
            try {exportProject(d,directory,output,&cancel,options);}
            catch(const std::runtime_error &e){return std::string(e.what());}
            return std::string{};
        });
        // The renderer awaits the owner for one final check after writing the last block.
        while(worker.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready){
            if(progress.load()>=.85f)cancel.store(true);
            tasks.pump();
        }
        const auto result=worker.get();
        check(cancel && result=="Export cancelled","Late cancellation reported a successful export");
        check(!std::filesystem::exists(output) && !std::filesystem::exists(directory/"cancel-at-end.wav.tmp"),
              "Late cancellation left audio on disk");
    });
    test("R128 stereo 1-kHz calibration, true peak and silence",[&]{
        const auto meter=measureAudioFile(calibration);check(meter.frames==96000 && meter.integratedLufs,"Calibration duration/loudness missing");near(*meter.integratedLufs,-23,.15,"Stereo K-weighted calibration wrong");near(20*std::log10(meter.truePeak),-23,.15,"True peak calibration wrong");
        const auto blank=measureAudioFile(silent);check(!blank.integratedLufs && blank.truePeak==0,"Silence acquired a finite loudness or peak");
    });
    test("Integrated normalization is one linear gain and preserves duration",[&]{
        AudioMasteringOptions options;options.normalization=ExportNormalization::IntegratedLoudness;options.targetLufs=-18;const auto output=directory/"normalized.wav";
        const auto report=masterAudioFile(calibration,output,WavEncoding::Float32,options);check(report.completed && report.targetReached && !report.peakLimited && !report.ditherApplied,"Normal loudness target not reached");near(*report.after.integratedLufs,-18,.1,"Output loudness not at target");
        const auto a=read(calibration),b=read(output);check(a.size()==b.size(),"Normalization changed timing");const double gain=std::pow(10.,report.gainDb/20.);for(std::size_t i=0;i<a.size();++i)near(b[i],a[i]*gain,1e-7,"Normalization compressed/changed waveform");
    });
    test("High crest factor is peak constrained and reports unreachable LUFS",[&]{
        const auto source=directory/"crest.wav";auto audio=sine(144000,.003);audio[48000]=audio[48001]=1;write(source,audio);
        AudioMasteringOptions options;options.normalization=ExportNormalization::IntegratedLoudness;options.targetLufs=-6;options.targetPeakDbtp=-3;const auto report=masterAudioFile(source,directory/"crest-normalized.wav",WavEncoding::Float32,options);
        check(report.peakLimited && !report.targetReached && report.after.integratedLufs && *report.after.integratedLufs< -6,"Unreachable loudness target silently claimed");check(report.after.truePeak<=std::pow(10.,-3./20.)*(1+1e-7),"Peak-constrained render exceeded ceiling");
    });
    test("Intersample true peak, 16/24-bit dither and final ceiling are verified",[&]{
        const auto source=directory/"intersample.wav";auto audio=sine(96000,.9,12000,std::numbers::pi/4);write(source,audio);const auto measured=measureAudioFile(source);const auto samplePeak=*std::max_element(audio.begin(),audio.end());check(measured.truePeak>samplePeak*1.1,"True-peak meter only measured sample peaks");
        for(auto encoding:{WavEncoding::Pcm16,WavEncoding::Pcm24}){AudioMasteringOptions options;options.normalization=ExportNormalization::TruePeak;options.dither=ExportDither::Tpdf;const auto output=directory/(encoding==WavEncoding::Pcm16?"truepeak16.wav":"truepeak24.wav");const auto report=masterAudioFile(source,output,encoding,options);int format=0;auto samples=read(output,&format);check(format==(encoding==WavEncoding::Pcm16?SF_FORMAT_PCM_16:SF_FORMAT_PCM_24) && samples.size()==audio.size() && report.ditherApplied,"Wrong integer encoding or duration");check(report.after.truePeak<=std::pow(10.,-.05)*(1+1e-7) && report.after.truePeak>std::pow(10.,-.05)*.98,"Quantized/dithered output missed its true-peak target");}
    });
    test("TPDF is deterministic, unbiased and independent across stereo channels",[&]{
        AudioMasteringOptions options;options.dither=ExportDither::Tpdf;const auto first=directory/"dither-a.wav",second=directory/"dither-b.wav";masterAudioFile(silent,first,WavEncoding::Pcm16,options);masterAudioFile(silent,second,WavEncoding::Pcm16,options);const auto a=read(first),b=read(second);check(a==b,"Same seed produced different quantization");
        double left=0,right=0,squares=0,cross=0;const auto frames=a.size()/2;for(std::size_t i=0;i<frames;++i){const double l=a[i*2]*32768.,r=a[i*2+1]*32768.;check(std::abs(l)<=1 && std::abs(r)<=1,"TPDF zero-input range exceeded one integer step");left+=l;right+=r;squares+=l*l;cross+=l*r;}
        near(left/frames,0,.01,"Dither left DC bias");near(right/frames,0,.01,"Dither right DC bias");near(squares/frames,.25,.01,"Quantized TPDF zero-input variance wrong");near(cross/frames,0,.01,"Dither stereo channels correlated");
        options.dither=ExportDither::None;masterAudioFile(silent,directory/"no-dither.wav",WavEncoding::Pcm16,options);for(auto sample:read(directory/"no-dither.wav"))check(sample==0,"Disabled dither changed digital silence");
    });
    test("Silence, too-short LUFS, invalid settings and existing output are explicit",[&]{
        AudioMasteringOptions options;options.normalization=ExportNormalization::IntegratedLoudness;const auto report=masterAudioFile(silent,directory/"blank-normalized.wav",WavEncoding::Float32,options);check(report.gainDb==0 && report.after.truePeak==0 && !report.after.integratedLufs,"Silence was boosted");
        const auto shortFile=directory/"short.wav";write(shortFile,sine(4800,.1));rejects([&]{masterAudioFile(shortFile,directory/"short-out.wav",WavEncoding::Float32,options);},"Unmeasurable short LUFS silently accepted");check(!std::filesystem::exists(directory/"short-out.wav"),"Failed loudness render committed output");
        options.dither=ExportDither::Tpdf;rejects([&]{validateMastering(options,WavEncoding::Float32);},"Float dither accepted");options.dither=ExportDither::None;options.targetLufs=std::numeric_limits<double>::quiet_NaN();rejects([&]{validateMastering(options,WavEncoding::Pcm16);},"NaN target accepted");
        options={};auto before=read(calibration);rejects([&]{masterAudioFile(silent,calibration,WavEncoding::Pcm16,options);},"Existing output replaced");check(read(calibration)==before,"Existing audio changed after refusal");
    });
    test("Nonfinite input and cancellation never commit a final file",[&]{
        const auto bad=directory/"nonfinite.wav";auto samples=sine(48000,.1);samples[900]=std::numeric_limits<float>::quiet_NaN();write(bad,samples);rejects([&]{measureAudioFile(bad);},"Nonfinite samples entered the loudness meter");
        std::atomic<bool> cancel{true};rejects([&]{masterAudioFile(calibration,directory/"cancelled.wav",WavEncoding::Pcm16,{},&cancel);},"Cancellation ignored");check(!std::filesystem::exists(directory/"cancelled.wav"),"Cancelled mastering committed output");
    });
    test("Concurrent offline meters serialize upstream global initialization safely",[&]{
        AudioMeasurement a,b;std::exception_ptr failure;std::jthread thread([&]{try{a=measureAudioFile(calibration);}catch(...){failure=std::current_exception();}});b=measureAudioFile(calibration);thread.join();if(failure)std::rethrow_exception(failure);check(a.integratedLufs && b.integratedLufs && a.frames==b.frames,"Concurrent measurement lost data");near(*a.integratedLufs,*b.integratedLufs,0,"Concurrent meters disagreed");
    });
    test("Cancellation during the integer write removes private output and preserves source",[&]{
        const auto source=directory/"cancel-source.wav",output=directory/"cancel-running.wav";write(source,sine(2000000,.1));const auto sourceSize=std::filesystem::file_size(source);std::atomic<bool> cancel{false},done{false};std::exception_ptr failure;
        std::jthread worker([&]{try{AudioMasteringOptions options;options.dither=ExportDither::Tpdf;masterAudioFile(source,output,WavEncoding::Pcm24,options,&cancel);}catch(...){failure=std::current_exception();}done.store(true,std::memory_order_release);});
        bool sawPartial=false;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(!done.load(std::memory_order_acquire) && std::chrono::steady_clock::now()<deadline){for(const auto &entry:std::filesystem::directory_iterator(directory)){const auto name=entry.path().filename().string();if(name.starts_with("cancel-running.wav.mastering-") && entry.file_size()>100000){sawPartial=true;break;}}if(sawPartial)break;std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        cancel.store(true);worker.join();check(sawPartial && failure,"Cancellation did not exercise a partial output");try{std::rethrow_exception(failure);}catch(const std::exception &error){check(std::string(error.what())=="Export cancelled","Wrong partial-write failure");}
        check(!std::filesystem::exists(output) && std::filesystem::file_size(source)==sourceSize,"Cancelled write committed output or changed source");for(const auto &entry:std::filesystem::directory_iterator(directory))check(!entry.path().filename().string().starts_with("cancel-running.wav.mastering-"),"Cancelled write retained private temporary");
    });
    test("Project export routes mastering once and default float audio stays identical",[&]{
        Document d;d.bpm=120;d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(calibration);d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;d.patterns[0].notes={{newId(),Beat(0),Beat(2),Pitch{},1,d.channels[0].id}};d.clips[0].length=Beat(2);
        const auto before=d;ExportOptions options;options.tailSeconds=0;AudioMasteringReport report;options.masteringReport=&report;const auto plain=directory/"project-plain.wav";exportProject(d,directory,plain,nullptr,options);check(!report.completed,"Disabled processing changed export path");
        options.mastering.normalization=ExportNormalization::IntegratedLoudness;options.mastering.targetLufs=-20;options.mastering.dither=ExportDither::Tpdf;options.wavEncoding=WavEncoding::Pcm24;const auto output=directory/"project-mastered.wav";exportProject(d,directory,output,nullptr,options);check(d==before && report.completed && report.ditherApplied && report.targetReached && report.after.frames==read(plain).size()/2,"Export integration changed document/duration or ignored options");near(*report.after.integratedLufs,-20,.1,"Project export loudness mismatch");
    });
    test("OGG/MP3 normalize before encoding, omit PCM dither and publish reports only on success",[&]{
        std::array<wchar_t,32768> encoder{};
        if(_wsearchenv_s(L"ffmpeg.exe",L"PATH",encoder.data(),encoder.size()) || !encoder[0]){std::cout<<"SKIP lossy mastering: FFmpeg unavailable\n";return;}
        Document d;d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(calibration);d.patterns[0].notes={{newId(),Beat(0),Beat(2),Pitch{},1,d.channels[0].id}};d.clips[0].length=Beat(2);
        ExportOptions options;options.tailSeconds=0;options.wavEncoding=WavEncoding::Pcm16;options.mastering.normalization=ExportNormalization::IntegratedLoudness;options.mastering.targetLufs=-20;options.mastering.dither=ExportDither::Tpdf;AudioMasteringReport report;options.masteringReport=&report;
        for(const auto *extension:{"ogg","mp3"}){const auto output=directory/(std::string("normalized-lossy.")+extension);exportProject(d,directory,output,nullptr,options);check(std::filesystem::file_size(output)>100 && report.completed && report.preLossyEncoding && !report.ditherApplied && report.after.integratedLufs,"Lossy export ignored normalization or claimed PCM dither");near(*report.after.integratedLufs,-20,.1,"Lossy pre-encoding loudness not at target");}
        std::atomic<bool> cancel{true};const auto cancelled=directory/"cancelled-lossy.mp3";rejects([&]{exportProject(d,directory,cancelled,&cancel,options);},"Cancelled lossy mastering succeeded");check(!report.completed && !std::filesystem::exists(cancelled),"Failed encoder published stale mastering success");
    });
    std::cout<<"Mastering tests: "<<passed<<" passed, "<<failed<<" failed; fixtures="<<pathToUtf8(directory)<<'\n';return failed?1:0;
}
