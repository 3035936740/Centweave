// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/PluginFormat.h"
#include "plugins/RemoteInstrument.h"
#include <algorithm>

namespace cw {
bool AppShell::beginAudioGraphEdit(std::string title,std::string item,std::function<void()> apply) {
    if(audioGraphEdit_ || projectAudioLoad_ || addedAudioPending_ || closeApproved_ ||
       pendingProjectAction_!=ProjectAction::None || exportFuture_.valid() || recordingOwnsTimeline() ||
       recordingOpen_ || latencyProbe_ || quiescingPluginRestart_ || deferredPluginRestarts_ ||
       liveSourceRestartPending_)return false;
    auto &edit=audioGraphEdit_.emplace();
    edit.title=std::move(title);
    edit.item=std::move(item);
    edit.apply=std::move(apply);
    edit.song=playing_ || paused_;
    edit.paused=paused_;
    edit.toolbarPaused=toolbarPaused_;
    edit.anchor=playbackAnchor_;
    // Freeze on the click. Stop joins any in-flight callback after the overlay
    // has been presented, before we touch ownership, routing or plugin state.
    if(playing_ && device_)device_->holdPlayback(true);
    if(rollPreview_ && auditionDevice_)auditionDevice_->holdPlayback(true);
    if(g_)g().requestRedraw(0);
    return true;
}

void AppShell::restoreAudioGraphTransport(const AudioGraphEdit &edit) {
    if(edit.closeRequested || document_.channels.empty() || (!device_ && !headlessAudio_))return;
    if(edit.pattern){
        const auto &p=*edit.pattern;
        if(std::ranges::find(document_.patterns,p.range.patternId,&Pattern::id)==document_.patterns.end())return;
        if(p.selection){
            auto channel=std::ranges::find(document_.channels,p.channel,&Channel::id);
            if(channel==document_.channels.end())return;
            channelIndex_=std::size_t(channel-document_.channels.begin());
        }
        playRollRange(p.range,p.repeat,p.selection?&*p.selection:nullptr,p.startBeat);
    }else if(edit.song){
        if(!edit.paused)play();
        else{
            const auto rate=device_?device_->sampleRate():48000;
            prepareStoppedMainAudio(rate,device_?device_->pluginBridgeFrames():512);
            engine_.setLoop(loop_);
            const auto frame=restartResumePoint_ && restartResumePoint_->rate==rate?restartResumePoint_->frame:
                std::uint64_t(TempoMap(document_).secondsAt(seekBeat_)*rate);
            engine_.seek(frame,device_?device_->playbackServiceFrames():audioSettings_.bufferFrames);
            engine_.setMetronome(metronome_);
            paused_=true;
            toolbarPaused_=edit.toolbarPaused;
            status_="Paused at the current position.";
        }
        playbackAnchor_=edit.anchor;
    }
}

void AppShell::pollAudioGraphEdit() {
    using Stage=AudioGraphEdit::Stage;
    auto &edit=*audioGraphEdit_;
    if(!edit.presented)return;
    PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
    try{
        if(edit.stage==Stage::Pause){
            if(rollPreview_ && auditionGraph_ && channelIndex_<document_.channels.size()){
                const auto &score=*auditionGraph_->score;
                edit.patternPaused=!auditioning_;
                edit.rate=auditionDevice_?auditionDevice_->sampleRate():48000;
                edit.frame=auditionEngine_.position();
                edit.pattern.emplace(PendingPatternStart{*rollPreview_,auditionEngine_.loopEnabled(),{},
                    TempoMap(score).beatAt(double(edit.frame)/edit.rate),document_.channels[channelIndex_].id});
                if(!edit.pattern->repeat && !score.patterns.empty()){
                    auto &ids=edit.pattern->selection.emplace();
                    for(const auto &note:score.patterns.front().notes)ids.insert(note.id);
                }
            }else if(edit.song)edit.rate=device_?device_->sampleRate():48000;
            stop(edit.song?&edit.frame:nullptr,StopReason::PlaybackTransition);
            if(device_)device_->holdPlayback(false);
            if(edit.song)rememberStoppedPlayback(edit.frame,edit.rate,renderedTimeline());
            edit.stage=Stage::Apply;
        }
        if(edit.stage==Stage::Apply){
            if(edit.apply){
                // Capture before mutating the document so Undo includes edits
                // made in the native editor, including the removed effect.
                if(!edit.captures){
                    checkPluginCapture();
                    edit.captures=std::make_shared<StoppedGraphCapture>();
                    engine_.beginStoppedGraphCapture(document_,*edit.captures);
                    if(auditionStateEditable())auditionEngine_.beginStoppedGraphCapture(document_,*edit.captures);
                }
                if(!edit.captures->poll())return;
                engine_.captureStates(document_,false,nullptr,true,nullptr,edit.captures.get());
                if(auditionStateEditable())auditionEngine_.captureStates(document_,false,nullptr,true,nullptr,edit.captures.get());
                edit.captures.reset();
                edit.apply();
                if(edit.modified){
                    auditionGraph_.reset();
                    auditionEngine_.releasePrepared(&edit.retiring);
                    addedAudioPending_=false;
                    if(document_.channels.empty() || !device_){
                        engine_.releasePrepared(&edit.retiring);
                        preparedDocument_.reset();
                        preparedRollPlugins_.reset();
                    }else beginProjectAudioLoad(true);
                }
            }else{
                // The scanner and the isolated plugin constructor run off-thread.
                // A later queued import gets its own progress and transport.
                const auto queued=pluginImports_.size();
                if(queued)pollPluginImports();
                if(queued && pluginImports_.size()==queued)return;
                if(addedAudioPending_ && !beginAddedAudioLoad())edit.failed=true;
            }
            edit.stage=Stage::Load;
        }
        if(edit.stage==Stage::Load){
            if(projectAudioLoad_){
                projectAudioLoad_->presented=true;
                pollProjectAudioLoad();
                if(projectAudioLoad_)return;
            }
            edit.stage=Stage::Retire;
            edit.retireCount=edit.retiring.size();
            if(edit.retireCount)return;
        }
        if(edit.stage==Stage::Retire){
            if(!edit.retiring.empty()){
                edit.retiring.pop_back();
                if(!edit.retiring.empty())return;
            }
            if(edit.pattern && patternWarmupPending())pollPatternWarmups();
            if(PluginWorkerAudioClient::GraphExitScope::pending() ||
               (edit.pattern && patternWarmupPending()))return;
            edit.stage=Stage::Resume;
            if(!edit.failed && edit.modified)return;
        }
        if(!edit.failed){
            auto previous=status_;
            restoreAudioGraphTransport(edit);
            if(!edit.modified)status_=std::move(previous);
        }
    }catch(const std::exception &error){
        edit.captures.reset();
        if(device_)device_->holdPlayback(false);
        if(auditionDevice_)auditionDevice_->holdPlayback(false);
        // A rejected edit leaves the original stopped graph available.
        if(!edit.modified && edit.stage==Stage::Apply){
            edit.stage=Stage::Resume;
            try{restoreAudioGraphTransport(edit);}catch(const std::exception &){}
        }
        status_=error.what();
    }
    const bool close=edit.closeRequested;
    audioGraphEdit_.reset();
    if(close)requestProjectAction(ProjectAction::Close);
    if(g_)g().requestRedraw(0);
}

void AppShell::drawAudioGraphEdit(){
    using Stage=AudioGraphEdit::Stage;
    auto &edit=*audioGraphEdit_;
    if(!edit.presented && channelIndex_<document_.channels.size() && g().isWindowFront(channelSettingsKey()))
        channelSettingsBeforeLoad_=document_.channels[channelIndex_].id;
    edit.presented=true;
    int percent=0;
    const bool pausing=(edit.song && !edit.paused) || (rollPreview_ && auditioning_);
    const char *stage=pausing?L("Pausing playback..."):L("Preparing changes...");
    if(edit.stage==Stage::Apply){
        percent=15;
        if(edit.captures && edit.captures->size())
            percent+=int(20*edit.captures->completed()/edit.captures->size());
        stage=edit.apply?L("Saving plugin states..."):L("Loading plugin...");
    }else if(edit.stage==Stage::Load && projectAudioLoad_){
        const auto &load=*projectAudioLoad_;
        const auto count=load.sources.size();
        const auto done=load.loaded.size();
        percent=35+int(50*done/std::max(std::size_t(1),count));
        stage=done<count?L("Preparing audio"):L("Connecting instruments and mixer...");
        if(load.stage==ProjectAudioLoad::Stage::Origins){percent=88;stage=L("Capturing initial instrument states...");}
        if(load.stage==ProjectAudioLoad::Stage::Midi){percent=90;stage=L("Preparing MIDI input...");}
        if(load.stage==ProjectAudioLoad::Stage::Keyboard){percent=92;stage=L("Preparing keyboard preview...");}
    }else if(edit.stage==Stage::Retire){
        percent=95;
        if(edit.retireCount)percent+=int(4*(edit.retireCount-edit.retiring.size())/edit.retireCount);
        stage=edit.pattern && patternWarmupPending()?L("Preparing pattern instruments..."):L("Releasing plugins...");
    }else if(edit.stage==Stage::Resume){
        percent=100;
        stage=L("Done");
    }
    const float w=g().width(),h=g().height(),width=std::clamp(w-32.f,160.f,436.f);
    const gui::Rect card{std::round((w-width)*.5f),std::round((h-118.f)*.5f),width,118.f};
    const auto &theme=g().theme();
    auto &draw=g().dl();
    if(!edit.backdrop.empty())g().drawBackdrop(edit.backdrop);
    draw.fill({0,0,w,h},edit.backdrop.empty()?theme.desktop:gui::rgba(0,0,0,100));
    draw.roundFill(card.grow(3),5,theme.shadow);
    draw.roundFill(card,4,theme.panel);
    draw.roundStroke(card,4,theme.separator);
    g().label({card.x+16,card.y+11,width-90,24},edit.title,theme.text,theme.titleFont);
    g().label({card.right()-78,card.y+11,62,24},std::to_string(percent)+"%",theme.accent,theme.titleFont,gui::Align::Right);
    g().label({card.x+16,card.y+38,width-32,20},edit.item,theme.textDim,theme.fontSize);
    const gui::Rect progress{card.x+16,card.y+66,width-32,6};
    draw.roundFill(progress,2,theme.desktop);
    if(percent)draw.roundFill({progress.x,progress.y,progress.w*float(percent)/100.f,progress.h},2,theme.accent);
    g().label({card.x+16,card.y+81,width-32,23},stage,theme.textDim,theme.smallFont);
    // Long-running scans and worker shutdown need polling, not a full-speed
    // repaint loop. Only the first and final handoffs need the next frame now.
    g().requestRedraw(edit.stage==Stage::Resume || edit.stage==Stage::Pause?0:.008);
}
} // namespace cw
