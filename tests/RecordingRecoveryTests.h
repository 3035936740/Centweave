// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/RecordingRecovery.h"
#include "core/ExclusiveWav.h"
inline void recordingRecoveryTests(const std::filesystem::path &out){
    test("Repeated WAV finalization releases the file descriptor on every path",[&]{
        const auto file=out/("descriptor-"+newId()+".wav");
        const auto nextDescriptor=[]{
#ifdef _WIN32
            int fd=_open("NUL",_O_RDONLY|_O_NOINHERIT);
            check(fd>=0 && _close(fd)==0,"Cannot probe CRT descriptors");
#else
            int fd=::open("/dev/null",O_RDONLY);
            check(fd>=0 && ::close(fd)==0,"Cannot probe descriptors");
#endif
            return fd;
        };
        const auto before=nextDescriptor();
        for(int i=0;i<128;++i){
            {
                ExclusiveWav wav;
                wav.open(file,48000,1);
                const float sample=.25f;
                check(sf_writef_float(wav.get(),&sample,1)==1,"Cannot write sample");
                if(i%2)check(wav.close() && wav.close(),"Finalization or repeat close failed");
            }
            ExclusiveWav duplicate;
            rejects([&]{duplicate.open(file,48000,1);});
            check(std::filesystem::remove(file),"Existing recording was removed or locked");
        }
        ExclusiveWav invalid;
        rejects([&]{invalid.open(file,48000,0);});
        check(!std::filesystem::exists(file),"Invalid WAV creation left an output");
        check(nextDescriptor()==before,"WAV descriptors leaked");
    });
    test("Concurrent stable IDs remain unique for recording checkpoint workers",[]{
        std::array<std::vector<std::string>,4> ids;std::vector<std::jthread> threads;
        for(std::size_t i=0;i<ids.size();++i)threads.emplace_back([&,i]{for(unsigned n=0;n<1024;++n)ids[i].push_back(newId());});
        for(auto &thread:threads)thread.join();std::unordered_set<std::string> unique;
        for(const auto &batch:ids)for(const auto &id:batch)check(unique.insert(id).second,"Worker/GUI ID collision");
    });
    test("Cancelled recording scans and rejected origins leave an empty folder untouched",[&]{
        const auto folder=out/("unused-recording-"+newId());
        std::atomic<bool> cancel{true};
        rejects([&]{scanRecordings(folder,&cancel);});
        std::filesystem::create_directory(folder);
        rejects([&]{scanRecordings(folder,&cancel);});
        cancel.store(false);
        check(scanRecordings(folder,&cancel).takes.empty(),"Empty recording folder reported a take");
        RecordingOrigin origin;
        origin.punch=RecordingPunchOrigin{}; // No project snapshot.
        rejects([&]{AudioRecorder invalid(folder/"take.wav",48000,1,64,64,origin);});
        check(std::filesystem::is_empty(folder),"Rejected recording left a lock or output file behind");
    });
    test("Recorder checkpoints stay locked until finish and can be acknowledged",[&]{
        const auto folder=std::filesystem::absolute(out/("checkpoint-"+newId()));std::filesystem::create_directory(folder);const auto wav=folder/"take.wav";
        AudioRecorder recorder(wav,44100,1,20000,4096,RecordingOrigin{7.125,{}});std::array<float,2048> data{};std::fill(data.begin(),data.end(),.25f);recorder.push(data.data(),2048);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(recorder.checkpointedFrames()<2048){check(std::chrono::steady_clock::now()<deadline,"Initial checkpoint stalled");std::this_thread::sleep_for(std::chrono::milliseconds(2));}
        const auto journal=recordingJournalPath(wav);const auto active=scanRecordings(folder);check(active.takes.size()==1 && active.takes[0].active,"Active recorder not protected");rejects([&]{recoverRecording(journal,folder/"blocked.wav");});rejects([&]{acknowledgeRecording(journal);});
        recorder.finish();auto take=readRecordingTake(journal);check(take.closed && take.confirmed==2048 && take.captured==2048 && take.beat==7.125,"Final checkpoint lost context");
        auto result=recoverRecording(journal,folder/"restored.wav");const auto sample=SampleAsset::load(result.path);check(sample.frames()==2048 && sample.sampleRate==44100 && std::all_of(sample.stereo.begin(),sample.stereo.end(),[](float f){return f==.25f;}),"Recovered mono samples changed");
        acknowledgeRecording(journal);check(scanRecordings(folder).takes.empty() && std::filesystem::exists(wav),"Acknowledgement removed audio or kept pending notice");
        rejects([&]{AudioRecorder duplicate(wav,48000,1);});
    });
    test("Final recovery checkpoint preserves device interruption and optional gap",[&]{
        for(const RecordingDeviceInterruption &interruption:{
                RecordingDeviceInterruption{},RecordingDeviceInterruption{RecordingCaptureGap{44100,0}},
                RecordingDeviceInterruption{RecordingCaptureGap{44100,32}},
                RecordingDeviceInterruption{RecordingCaptureGap{48000,std::nullopt}}}){
            const auto wav=out/("capture-gap-"+newId()+".wav");
            AudioRecorder recorder(wav,48000,1,64,64);
            std::array<float,16> audio;
            audio.fill(.125f);
            recorder.push(audio.data(),audio.size());
            const auto journal=recordingJournalPath(wav);
            check(!readRecordingTake(journal).deviceInterruption,"Active checkpoint unexpectedly reported an interruption");
            recorder.finish(interruption);
            const auto take=readRecordingTake(journal);
            check(take.closed && take.deviceInterruption &&
                  take.deviceInterruption->captureGap==interruption.captureGap &&
                  take.confirmed==16 && !take.dropped && !take.paddedInput,
                  "Final checkpoint lost device gap or counted it as captured audio");
            const auto recovered=recoverRecording(journal,out/("gap-recovered-"+newId()+".wav"));
            const auto sample=SampleAsset::load(recovered.path);
            check(sample.frames()==audio.size() &&
                  std::all_of(sample.stereo.begin(),sample.stereo.end(),[](float value){return value==.125f;}),
                  "Device gap metadata changed recovered PCM");
            if(interruption.captureGap){
                auto json=nlohmann::json::parse(std::ifstream(journal));
                json.erase("deviceInterrupted");
                {std::ofstream file(journal);file<<json;}
                const auto legacy=readRecordingTake(journal);
                check(legacy.deviceInterruption && legacy.deviceInterruption->captureGap==interruption.captureGap,
                      "Previous gap-only checkpoint lost its interruption");
            }
        }
    });
    test("Checkpoint readers do not block periodic atomic publication",[&]{
        const auto folder=std::filesystem::absolute(out/("checkpoint-readers-"+newId()));std::filesystem::create_directory(folder);const auto wav=folder/"take.wav";
        AudioRecorder recorder(wav,48000,1,96000,65536);std::atomic<bool> okay{true};std::vector<std::jthread> readers;
        for(unsigned i=0;i<2;++i)readers.emplace_back([&](std::stop_token stop){while(!stop.stop_requested()){try{const auto take=readRecordingTake(recordingJournalPath(wav));if(take.confirmed>take.captured || take.paddedInput>take.captured)okay.store(false);}catch(...){okay.store(false);}}});
        std::vector<float> data(24000,.125f);recorder.push(data.data(),24000);recorder.push(nullptr,24000);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(recorder.checkpointedFrames()<48000){if(!recorder.recoveryHealthy()){for(auto &reader:readers)reader.request_stop();for(auto &reader:readers)reader.join();recorder.finish();}check(std::chrono::steady_clock::now()<deadline,"Concurrent reader prevented recording checkpoint");std::this_thread::sleep_for(std::chrono::milliseconds(2));}
        for(auto &reader:readers)reader.request_stop();for(auto &reader:readers)reader.join();recorder.finish();check(okay.load() && recorder.recoveryHealthy(),"Reader observed partial metadata or blocked publication");
        const auto journal=recordingJournalPath(wav);
        check(readRecordingTake(journal).paddedInput==24000,"Checkpoint lost the missing-input count");
        auto json=nlohmann::json::parse(std::ifstream(journal));
        json["paddedInput"]=48001u;
        {std::ofstream file(journal);file<<json;}
        rejects([&]{readRecordingTake(journal);});
        json.erase("paddedInput");
        {std::ofstream file(journal);file<<json;}
        check(readRecordingTake(journal).paddedInput==0,"Legacy checkpoint did not default to zero input padding");
    });
    test("Killed recording process recovers confirmed raw audio despite damaged WAV header",[&]{
        struct Handle {HANDLE value=nullptr;~Handle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}};
        const auto folder=std::filesystem::absolute(out/("crashed-recording-"+newId()));std::filesystem::create_directory(folder);const auto wav=folder/pathFromUtf8("\u5f55\u97f3.wav");
        const auto executable=pathFromUtf8(CW_APP_PATH);Handle job;job.value=CreateJobObjectW(nullptr,nullptr);check(job.value!=nullptr,"Crash probe job unavailable");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;check(SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits))!=0,"Crash probe job setup failed");
        auto command=L"\""+executable.wstring()+L"\" --recording-crash-fixture \""+wav.wstring()+L"\"";std::vector<wchar_t> cmd(command.begin(),command.end());cmd.push_back(0);
        STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
        SECURITY_ATTRIBUTES security{sizeof(security),nullptr,TRUE};Handle outputRead,outputWrite;check(CreatePipe(&outputRead.value,&outputWrite.value,&security,4096)!=0,"Crash recorder diagnostic pipe failed");SetHandleInformation(outputRead.value,HANDLE_FLAG_INHERIT,0);
        startup.dwFlags=STARTF_USESTDHANDLES;startup.hStdInput=nullptr;startup.hStdOutput=startup.hStdError=outputWrite.value;
        check(CreateProcessW(executable.c_str(),cmd.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW|CREATE_SUSPENDED,nullptr,nullptr,&startup,&process)!=0,"Crash recorder child failed to start");
        Handle child{process.hProcess},thread{process.hThread};
        if(!AssignProcessToJobObject(job.value,child.value)){TerminateProcess(child.value,2);WaitForSingleObject(child.value,2000);throw std::runtime_error("Crash recorder job assignment failed");}
        check(ResumeThread(thread.value)!=DWORD(-1),"Crash recorder resume failed");
        const auto journal=recordingJournalPath(wav);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(12);RecordingTake take;
        for(;;){if(WaitForSingleObject(child.value,0)!=WAIT_TIMEOUT){std::array<char,4096> error{};DWORD available=0,count=0;PeekNamedPipe(outputRead.value,nullptr,0,nullptr,&available,nullptr);if(available)ReadFile(outputRead.value,error.data(),std::min<DWORD>(available,4095),&count,nullptr);throw std::runtime_error(std::string("Crash recorder exited before checkpoint: ")+std::string(error.data(),count));}if(std::filesystem::exists(journal)){take=readRecordingTake(journal);if(take.confirmed==48000)break;}check(std::chrono::steady_clock::now()<deadline,"Crash checkpoint not published");std::this_thread::sleep_for(std::chrono::milliseconds(5));}
        check(!take.closed && take.captured==48000 && take.beat==5.25,"Checkpoint does not represent a live take");
        const auto snapshot=loadProject(take.snapshot);check(snapshot.patterns[0].notes.size()==1 && snapshot.patterns[0].notes[0].pitch.value==431.125,"Recording project snapshot changed notes");
        check(scanRecordings(folder).takes[0].active,"Live child recording was offered for recovery");
        check(TerminateProcess(child.value,91)!=0 && WaitForSingleObject(child.value,5000)==WAIT_OBJECT_0,"Owned recording child did not terminate");
        const auto scan=scanRecordings(folder);check(scan.takes.size()==1 && !scan.takes[0].active && !scan.takes[0].closed,"Crashed recording not discovered");
        {std::fstream damage(wav,std::ios::in|std::ios::out|std::ios::binary);damage.write("BROKENHEADER!",12);}
        auto bytes=[&]{std::ifstream input(wav,std::ios::binary);return std::string(std::istreambuf_iterator<char>(input),{});};const auto original=bytes();
        const auto recovered=recoverRecording(journal,folder/"recovered.wav");check(recovered.frames==48000 && recovered.missingFrames==0 && recovered.beat==5.25,"Crash recovery duration/origin mismatch");
        const auto audio=SampleAsset::load(recovered.path);check(audio.frames()==48000 && audio.sampleRate==48000,"Crash WAV metadata mismatch");
        for(std::size_t i=0;i<48000;++i){const auto expected=float(int(i%257)-128)/256;check(audio.stereo[i*2]==expected && audio.stereo[i*2+1]==-expected,"Crash recovery changed float audio");}
        check(bytes()==original,"Recovery modified retained source");rejects([&]{recoverRecording(journal,recovered.path);});rejects([&]{recoverRecording(journal,wav);});
        std::atomic<bool> cancel{true};rejects([&]{recoverRecording(journal,folder/"cancelled.wav",&cancel);});check(!std::filesystem::exists(folder/"cancelled.wav"),"Cancelled recovery left an output");
        std::filesystem::resize_file(wav,take.dataOffset+1000*8+3);const auto prefix=recoverRecording(journal,folder/"truncated-prefix.wav");check(prefix.frames==1000 && prefix.missingFrames==47000 && SampleAsset::load(prefix.path).frames()==1000,"Truncated source was not bounded to complete frames");
        auto json=nlohmann::json::parse(std::ifstream(journal));json["snapshot"]="../outside.cwv";{std::ofstream output(journal);output<<json.dump();}rejects([&]{readRecordingTake(journal);});const auto invalid=scanRecordings(folder);check(invalid.takes.size()==1 && !invalid.takes[0].error.empty(),"Invalid checkpoint silently disappeared");
        std::cout<<"RECORDING CRASH RECOVERY PASS: killed child, live lock, snapshot, damaged header, 48000 exact stereo frames, cancellation and truncated prefix\n";
    });
}
