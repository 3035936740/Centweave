// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include <algorithm>
#include <cstdio>
namespace cw {
void AppShell::refreshRecordingRecovery(bool autoOpen){
    if(recordingRecoveryFuture_.valid())return;
    recordingRecoveryAutoOpen_=autoOpen;recordingRecoveryError_.clear();recordingRecoveryRows_.clear();recordingRecoveryRow_=-1;recoveredRecording_.reset();
    auto folders = previousRecordingDirectories_;
    folders.insert(folders.begin(), storageDirectory(StorageLocation::Recordings));
    recordingRecoveryCancel_ = std::make_shared<std::atomic<bool>>(false);
    recordingRecoveryFuture_ = std::async(std::launch::async, [folders=std::move(folders), cancel=recordingRecoveryCancel_] {
        RecordingRecoveryJob result;
        for (const auto &folder : folders) {
            if (cancel->load()) break;
            std::error_code error;
            if (!std::filesystem::is_directory(folder, error)) continue;
            auto scan = scanRecordings(folder, cancel.get());
            result.scan.truncated |= scan.truncated;
            for (auto &take : scan.takes) {
                if (std::ranges::none_of(result.scan.takes, [&](const auto &known) { return known.journal == take.journal; }))
                    result.scan.takes.push_back(std::move(take));
            }
        }
        return result;
    });
}
void AppShell::startRecordingRecovery(){
    if(recordingRecoveryFuture_.valid() || recordingRecoveryRow_<0 || std::size_t(recordingRecoveryRow_)>=recordingRecoveryRows_.size())return;
    const auto take=recordingRecoveryRows_[std::size_t(recordingRecoveryRow_)];
    if(take.active)throw std::runtime_error("Recording is still active");
    recoveredJournal_=take.journal;recoveredRecording_.reset();recordingRecoveryError_.clear();
    const auto target=take.journal.parent_path()/("Recovered-"+newId()+".wav");
    recordingRecoveryCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=recordingRecoveryCancel_;
    recordingRecoveryFuture_=std::async(std::launch::async,[take,target,cancel]{RecordingRecoveryJob result;result.recovered=recoverRecording(take.journal,target,cancel.get());return result;});
}
void AppShell::addRecoveredRecording(){
    if(!recoveredRecording_ || recordingRecoveryFuture_.valid())return;
    if(recorder_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid() || pendingProjectAction_!=ProjectAction::None)throw std::runtime_error("Finish the active operation before adding recovered audio");
    const auto recovered=*recoveredRecording_;
    if(recovered.loop)importLoopRecordedTake(recovered.path,*recovered.loop,recovered.rate,recovered.compensationFrames,recovered.snapshot);
    else if(recovered.punch)importPunchRecordedTake(recovered.path,*recovered.punch,recovered.rate,recovered.compensationFrames,recovered.punchBoundaries,recovered.snapshot);
    else importAudioClips({&recovered.path,1},recovered.beat,recovered.sourceOffsetSeconds,/*recordedTake=*/true);
    playlistVisible_=true;recoveredRecording_.reset();
    try{confirmRecordingAdded(recovered.path);acknowledgeRecording(recoveredJournal_);refreshRecordingRecovery();status_="Recovered recording added; save the project.";}
    catch(const std::exception &e){recordingRecoveryError_=std::string(L("Take added; checkpoint kept: "))+e.what();}
}
void AppShell::recordingRecoveryPanel(){
    if(recordingRecoveryFuture_.valid() && recordingRecoveryFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){
        try{auto result=recordingRecoveryFuture_.get();if(!recordingRecoveryCancel_->load()){
            if(result.recovered)recoveredRecording_=std::move(result.recovered);
            else {recordingRecoveryRows_=std::move(result.scan.takes);recordingRecoveryTruncated_=result.scan.truncated;recordingRecoveryRow_=recordingRecoveryRows_.empty()?-1:0;
                const auto pending=std::find_if(recordingRecoveryRows_.begin(),recordingRecoveryRows_.end(),[](const auto &r){return !r.active && (r.confirmed>=2 || !r.error.empty());});
                if(pending!=recordingRecoveryRows_.end()){recordingRecoveryRow_=int(pending-recordingRecoveryRows_.begin());if(recordingRecoveryAutoOpen_)recordingRecoveryOpen_=true;}
            }
        }}catch(const std::exception &e){if(!recordingRecoveryCancel_->load())recordingRecoveryError_=L(e.what());}
        recordingRecoveryAutoOpen_=false;
    }
    auto f=dialog("recording-recovery",L("Recording recovery"),recordingRecoveryOpen_,620,540);
    if(f){
        const auto &t=g().theme();
        auto run=[&](auto action){try{action();}catch(const std::exception &e){recordingRecoveryError_=L(e.what());}};
        const bool busy=recordingRecoveryFuture_.valid();
        f->pushDisabled(busy);
        if(f->button(L("Rescan recordings")))run([&]{refreshRecordingRecovery();});
        f->popDisabled();
        if(busy){f->sameLine();if(f->button(L("Cancel recording recovery")))recordingRecoveryCancel_->store(true);f->text(L("Checking or copying recording data..."),t.accent);}
        f->dim(L("Recovery creates a new WAV. Original audio and project snapshots are retained."));
        f->dim(L("Only checkpointed frames are recovered; the newest audio may be missing."));
        f->pushDisabled(busy);
        {
            const float rowH=22;
            const gui::Rect box=f->row(140);
            g().inset(box);
            const gui::Rect list=box.shrink(1);
            const auto origin=g().beginScroll("takes",list,float(recordingRecoveryRows_.size())*rowH,recordingRecoveryScroll_);
            for(std::size_t i=0;i<recordingRecoveryRows_.size();++i){
                const auto &take=recordingRecoveryRows_[i];
                gui::Gui::Scope scope(g(),std::uint64_t(i));
                const gui::Rect row{list.x,origin.y+float(i)*rowH,list.w-10,rowH};
                if(row.bottom()<list.y || row.y>list.bottom())continue;
                const auto name=pathToUtf8((take.wav.empty()?take.journal:take.wav).filename());
                if(g().selectable(name+"##take",row,int(i)==recordingRecoveryRow_,f->enabled(),gui::Icon::Wave)){recordingRecoveryRow_=int(i);recoveredRecording_.reset();recordingRecoveryError_.clear();}
                g().label({row.right()-170,row.y,164,rowH},L(take.active?"Recording in progress":take.closed?"Closed take":"Interrupted take"),take.active?t.red:t.textDim,t.smallFont,gui::Align::Right);
            }
            g().endScroll();
            if(recordingRecoveryRows_.empty())g().label(box,L("No unfinished recordings found."),t.textDim,0,gui::Align::Center);
        }
        if(recordingRecoveryTruncated_)f->warning(L("Recording scan limit reached; some files were not listed."));
        if(recordingRecoveryRow_>=0 && std::size_t(recordingRecoveryRow_)<recordingRecoveryRows_.size()){
            const auto take=recordingRecoveryRows_[std::size_t(recordingRecoveryRow_)];
            char text[160];
            f->wrapped(pathToUtf8(take.wav),t.textDim);
            std::snprintf(text,sizeof(text),"%.6f",take.beat);f->valueRow(L(take.placementSpecified?"Target beat":"Original beat"),text);
            std::snprintf(text,sizeof(text),"%llu / %llu",static_cast<unsigned long long>(take.confirmed),static_cast<unsigned long long>(take.captured));f->valueRow(L("Checkpointed / captured frames"),text);
            if(take.compensationFrames){std::snprintf(text,sizeof(text),"%lld | %s: %.6f s",static_cast<long long>(take.compensationFrames),L("Source trim"),take.sourceOffsetSeconds);f->valueRow(L("Recording advance frames"),text);}
            if(take.rate){std::snprintf(text,sizeof(text),"%.3f s | %u Hz | %u ch",double(take.confirmed)/take.rate,take.rate,take.channels);f->text(text);}
            f->valueRow(L("Dropped frames"),std::to_string(take.dropped));
            if(take.paddedInput)f->valueRow(L("Silence-filled frames in captured take"),std::to_string(take.paddedInput));
            if(take.deviceInterruption){
                f->warning(L("Audio device interrupted the recording. WAV retained for review."));
                if(const auto &gap=take.deviceInterruption->captureGap;gap){
                    if(gap->frames && gap->nativeRate){
                        std::snprintf(text,sizeof(text),L("First device capture gap: %llu frames at %u Hz"),
                                      static_cast<unsigned long long>(*gap->frames),gap->nativeRate);
                        f->warning(text);
                    }else f->warning(L("The device reported a capture discontinuity without a reliable gap size."));
                }
            }
            if(!take.error.empty())f->warning(L(take.error.c_str()));
            const bool active=recorder_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid() || pendingProjectAction_!=ProjectAction::None;
            f->pushDisabled(active || take.active || take.confirmed<2 || !take.error.empty());
            if(f->button(L("Recover WAV copy"),gui::ButtonStyle::Accent))run([&]{startRecordingRecovery();});
            f->popDisabled();
            f->sameLine();
            f->pushDisabled(active || take.active || take.snapshot.empty());
            if(f->button(L("Open recording project snapshot")))run([&]{requestProjectAction(ProjectAction::Open,take.snapshot);});
            f->popDisabled();
            if(recoveredRecording_){
                f->wrapped(pathToUtf8(recoveredRecording_->path),t.green);
                f->valueRow(L("Recovered frames"),std::to_string(recoveredRecording_->frames));
                if(recoveredRecording_->missingFrames)f->valueRow(L("Missing checkpointed frames"),std::to_string(recoveredRecording_->missingFrames));
                f->pushDisabled(active || document_.channels.size()>=32);
                if(f->button(L("Add recovered recording")))run([&]{addRecoveredRecording();});
                f->popDisabled();
            }
            f->pushDisabled(active || take.active);
            if(f->button(L("Keep recording files only")))run([&]{acknowledgeRecording(take.journal);refreshRecordingRecovery();});
            f->popDisabled();
        }
        f->popDisabled();
        if(!recordingRecoveryError_.empty())f->text(recordingRecoveryError_,t.red);
    }
    endDialog("recording-recovery",f,540);
}
}
