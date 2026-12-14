// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sampler/StreamedSample.h"
#include <array>
// Included after the shared assertion/audio helpers in TestMain.cpp.
inline void streamingTests(const std::filesystem::path &out){
    const auto source=std::filesystem::absolute(out/pathFromUtf8("\u6d41\u5f0f-reference.wav"));
    test("Streaming fixture generation",[&]{
        SF_INFO info{};info.channels=2;info.samplerate=44100;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *file=sf_wchar_open(source.c_str(),SFM_WRITE,&info);check(file!=nullptr,"Streaming fixture open");
        std::array<float,8192> block{};bool okay=true;
        for(int offset=0;offset<132300;offset+=4096){const auto count=std::min(4096,132300-offset);
            for(int i=0;i<count;++i){const auto phase=double(offset+i)/44100;block[i*2]=float(.3*std::sin(2*std::numbers::pi*440*phase)+.05*std::sin(2*std::numbers::pi*2200*phase));block[i*2+1]=float(.2*std::sin(2*std::numbers::pi*673.2*phase));}
            okay=sf_writef_float(file,block.data(),count)==count && okay;
        }okay=sf_close(file)==0 && okay;check(okay,"Streaming fixture write");
    });
    test("Streaming cold-cache misses are reported and warmup restores readable frames",[&]{
        auto sample=SampleAsset::loadForPlayback(source,false,SampleLoadMode::Streaming);float left=0,right=0;int hint=-1;
        check(!sample.readFrame(100000,left,right,hint) && sample.stream->underruns()==1,"Cold cache miss silently passed");
        sample.stream->warm(100000,100001);check(sample.readFrame(100000,left,right,hint) && sample.stream->underruns()==1,"Warm cache failed or reset underrun evidence");
        sample.stream->request(0,StreamedSample::pageFrames*90); // Destruction joins a worker with queued reads.
    });
    test("Streamed linear and sinc match resident samples across edits and boundaries",[&]{
        double maximum=0;
        for(int quality=0;quality<2;++quality)for(bool reverse:{false,true}){
            SamplerSettings settings;settings.rootHz=440;settings.startSeconds=.12;settings.endSeconds=2.72;settings.loop=true;settings.reverse=reverse;settings.resamplingQuality=quality;
            SamplerInstrument memory(source,48000,settings,true,SampleLoadMode::Memory),stream(source,48000,settings,true,SampleLoadMode::Streaming);
            check(stream.usesStreaming() && !memory.usesStreaming(),"Wrong sampler storage path");
            for(auto *instrument:{&memory,&stream}){check(instrument->noteOn(1,431,.7) && instrument->noteOn(2,564.707394928,.4),"Streaming note start failed");}
            std::array<float,512> a{},b{};int rendered=0;bool pitch=false,off=false,seek=false;
            while(rendered<145000){
                if(rendered>=20000 && !pitch){memory.setPitch(1,880);stream.setPitch(1,880);pitch=true;}
                if(rendered>=40000 && !off){memory.noteOff(2);stream.noteOff(2);off=true;}
                if(rendered>=70000 && !seek){for(auto *instrument:{&memory,&stream}){instrument->silence();instrument->prefetchNote(1==quality?445:554.3,1.234567,true);check(instrument->seekNote(7,1==quality?445:554.3,.8,1.234567),"Stream fractional seek failed");}seek=true;}
                const int count=std::min(145000-rendered,(rendered/37)%2?256:37);memory.render(a.data(),count);stream.render(b.data(),count);
                for(int i=0;i<count*2;++i)maximum=std::max(maximum,std::abs(double(a[i])-b[i]));
                check(!stream.takeProcessingError(),"Offline stream cache/decode failure");rendered+=count;
            }
        }
        check(maximum<=1e-6,"Streaming changed pitch, envelope, reverse, loop or seek output");std::cout<<"STREAMING RESIDENT/OFFLINE peak difference "<<maximum<<"\n";
    });
    test("Realtime disk worker prefetch and stopped seek preserve resident audio",[&]{
        SamplerSettings settings;settings.loop=true;settings.resamplingQuality=1;
        SamplerInstrument memory(source,48000,settings,true,SampleLoadMode::Memory),stream(source,48000,settings,false,SampleLoadMode::Streaming);
        check(memory.noteOn(1,431,.7) && stream.noteOn(1,431,.7),"Realtime streaming note failed");
        std::array<float,512> a{},b{};double maximum=0;
        for(int i=0;i<240;++i){
            if(i==100){for(auto *instrument:{&memory,&stream}){instrument->silence();instrument->prefetchNote(564.707394928,1.675,true);check(instrument->seekNote(2,564.707394928,.6,1.675),"Stopped streaming seek failed");}}
            memory.render(a.data(),256);stream.render(b.data(),256);for(int k=0;k<512;++k)maximum=std::max(maximum,std::abs(double(a[k])-b[k]));
            check(!stream.takeProcessingError(),"Realtime streaming cache underrun");std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check(maximum<1e-6,"Realtime streaming differed from resident sampler");
        stream.silence();for(std::uint64_t id=1;id<=129;++id)check(stream.noteOn(id,440,.1),"Streaming polyphony note failed");check(stream.logicalVoices()==128 && stream.stolen()==1,"Streaming changed voice allocation");
        stream.render(b.data(),256);check(!stream.takeProcessingError(),"Streaming polyphony cache failure");
        std::cout<<"STREAMING REALTIME peak difference "<<maximum<<", 128 voices and stopped seek\n";
    });
    const auto longFile=std::filesystem::absolute(out/"long-stream.wav");
    constexpr std::uint64_t longFrames=33554432+8192,farFrame=30000000;
    test("Long audio exceeds resident limit with bounded pages and distant reads",[&]{
        // PCM16 stereo: the decoded stereo float size exceeds the old 256 MiB cap.
        std::ofstream file(longFile,std::ios::binary|std::ios::trunc);check(bool(file),"Long fixture open");
        auto u16=[&](unsigned n){file.put(char(n&255));file.put(char((n>>8)&255));};auto u32=[&](std::uint32_t n){u16(n&65535);u16(n>>16);};
        file.write("RIFF",4);u32(std::uint32_t(longFrames*4+36));file.write("WAVEfmt ",8);u32(16);u16(1);u16(2);u32(48000);u32(192000);u16(4);u16(16);file.write("data",4);u32(std::uint32_t(longFrames*4));
        file.seekp(std::streamoff(44+longFrames*4-1));file.put(0);
        auto mark=[&](std::uint64_t frame){file.seekp(std::streamoff(44+frame*4));u16(16384);u16(57344);};mark(0);mark(farFrame);mark(longFrames-1);file.close();check(bool(file),"Long fixture write");
        const auto info=SampleAsset::inspect(longFile);check(info.frames==longFrames && info.sampleRate==48000 && info.channels==2,"Long file metadata truncated");
        rejects([&]{SampleAsset::load(longFile);});
        auto sample=SampleAsset::loadForPlayback(longFile);check(sample.stream && sample.stereo.empty() && sample.frames()==longFrames,"Long playback still fully decoded");
        check(StreamedSample::cacheBytes==16*1024*1024,"Disk cache budget changed");
        sample.stream->warm(0,2,true);sample.stream->warm(farFrame,farFrame+2);
        float left=0,right=0;int hint=999;check(sample.readFrame(farFrame,left,right,hint),"Distant page not readable");near(left,.5,0,"Distant left PCM");near(right,-.25,0,"Distant right PCM");
        std::atomic<bool> readOkay{true};
        std::jthread reader([&](std::stop_token stop){int cursor=-1;while(!stop.stop_requested()){float a=0,b=0;if(!sample.readFrame(0,a,b,cursor) || a!=.5f || b!=-.25f)readOkay.store(false);}});
        for(std::uint64_t page=10;page<310;++page)sample.stream->warm(page*8192,page*8192+1);
        reader.request_stop();reader.join();check(readOkay.load(),"Concurrent cache replacement corrupted a leased/pinned page");
        check(sample.readFrame(0,left,right,hint) && left==.5f && right==-.25f,"Pinned onset evicted");
        sample.stream->warm(longFrames-2,longFrames);check(sample.readFrame(longFrames-1,left,right,hint) && left==.5f && right==-.25f,"Final partial page truncated");check(sample.stream->underruns()==0,"Warmup counted as underrun");
        std::cout<<"STREAMING LONG sourceFrames="<<longFrames<<", cacheBytes="<<StreamedSample::cacheBytes<<", residentVectorFrames="<<sample.stereo.size()/2<<"\n";
    });
    test("Long audio engine seek offline WAV and background waveform",[&]{
        Document d;d.masterGain=1;auto &channel=d.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(longFile);channel.mixer=0;
        channel.sampler.startSeconds=625;channel.sampler.endSeconds=626;channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;
        d.patterns[0].notes={{newId(),Beat{},Beat(1),Pitch{},1,channel.id}};d.clips[0].length=Beat(1);
        AudioEngine engine;engine.prepare(d,longFile,48000,false);check(engine.instrument(0)->usesStreaming(),"Engine did not select disk storage");
        std::vector<float> live(48000);engine.process(live.data(),24000);check(!engine.takePluginProcessingError(),"Long engine stream failed");
        near(live[0],.5*Note::velocityPlaybackGain,1e-7,"Long engine crop left");near(live[1],-.25*Note::velocityPlaybackGain,1e-7,"Long engine crop right");
        const auto rendered=out/("long-stream-render-"+newId()+".wav");check(!exportWav(d,longFile,rendered,48000,nullptr,0),"Unexpected long WAV tail limit");const auto wav=SampleAsset::load(rendered);
        check(wav.stereo.size()>=live.size(),"Long export shortened note");for(std::size_t i=0;i<live.size();++i)near(wav.stereo[i],live[i],1e-6,"Long realtime/offline differs");
        const auto peaks=SampleAsset::waveform(longFile);check(peaks.size()==256 && peaks[0]==.5f && peaks.back()==.5f && std::count(peaks.begin(),peaks.end(),.5f)==3,"Long waveform buckets lost impulses");
        std::atomic<bool> cancel{true};rejects([&]{SampleAsset::waveform(longFile,256,&cancel);});
        const auto saved=out/"long-stream.cwv";saveProject(d,saved);check(loadProject(saved)==d,"Long project roundtrip changed state");
    });
}
