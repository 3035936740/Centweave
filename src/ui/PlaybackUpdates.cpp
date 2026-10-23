// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
namespace cw {
void AppShell::cancelPlaybackCompilation(){
    playbackCompiler_.cancel();nativeSourceStaging_.cancelUnclaimed();playbackReady_.reset();playbackCompileTicket_=0;playbackCompileError_.clear();
    midiLoopRequestedEnd_=-1;midiLoopRequestedRevision_=UINT64_MAX;
}
void AppShell::preserveRetiredSourceStates(){
    std::string error;engine_.preserveRetiredSourceStates(history_,document_,error);
    if(!error.empty()){pluginStateUnsaved_=true;playbackCompileError_=error;status_="Outgoing plugin state could not be retained for Undo.";}
}
void AppShell::pollPlaybackCompilation(){
    nativeSourceStaging_.pump();
    if(auto ready=playbackCompiler_.take())if(ready->ticket==playbackCompileTicket_)playbackReady_=std::move(ready);
    if(!playbackReady_)return;
    if(!playing_ || playbackReady_->generation!=engine_.playbackGeneration() || playbackReady_->ticket!=playbackCompileTicket_){cancelPlaybackCompilation();return;}
    auto fail=[&](const char *message){
        playbackReady_.reset();playbackCompileTicket_=0;seekBeat_=playbackBeat();stop();preparedDocument_.reset();status_=message;
    };
    if(!playbackReady_->error.empty()){
        if(playbackReady_->sourceChange){playbackCompileError_=playbackReady_->error;playbackReady_.reset();playbackCompileTicket_=0;status_="Source update failed. Original sound continues; edits retained.";return;}
        const auto error=playbackReady_->error;midiError_=error;
        fail("Playback compilation failed. Playback stopped; edits retained.");return;
    }
    PlaybackQueueResult result;
    try{result=engine_.queueCompiledPlayback(playbackReady_->update,playbackReady_->generation);}
    catch(const std::exception &e){playbackCompileError_=e.what();playbackReady_.reset();playbackCompileTicket_=0;status_="Source update failed. Original sound continues; edits retained.";return;}
    if(result==PlaybackQueueResult::Busy)return;
    if(result==PlaybackQueueResult::Queued){
        if(playbackReady_->loopBoundary){midiLoopPublishedEnd_=playbackLoopEnd_;midiLoopPublishedRevision_=playbackLoopRevision_;}
        else preparedDocument_=playbackReady_->after;
        playbackReady_.reset();playbackCompileTicket_=0;status_="Playback update queued.";return;
    }
    if(result==PlaybackQueueResult::Stale){cancelPlaybackCompilation();return;}
    fail("Playback stopped: live update exceeds the supported scope.");
}
}
