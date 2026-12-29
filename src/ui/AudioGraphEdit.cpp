// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/PluginFormat.h"
#include "plugins/RemoteInstrument.h"
#ifdef _WIN32
#include "platform/windows/WindowOwner.h"
#endif
#include <algorithm>

namespace cw {
bool AppShell::beginAudioGraphEdit(std::string title,std::string item,std::function<void()> apply) {
    if(audioGraphEdit_ || projectAudioLoad_ || addedAudioPending_ || closeApproved_ ||
       pendingProjectAction_!=ProjectAction::None || exportFuture_.valid() || recordingOwnsTimeline() ||
       recordingOpen_ || latencyProbe_ || quiescingPluginRestart_ || deferredPluginRestarts_ ||
       liveSourceRestartPending_ || takeRestorePending())return false;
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
    // A headless tick can queue an edit while the window is minimized.
    // Never wait for its first painted frame if Windows is already closing.
    if(!edit.presented && !edit.closeRequested)return;
    PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
    try{
        if(edit.captureError){
            if(!edit.captures->drain())return;
            std::rethrow_exception(edit.captureError);
        }
        if(edit.stage==Stage::Pause){
            if(!edit.stopping){
                if(rollPreview_ && auditionGraph_ && channelIndex_<document_.channels.size()){
                    const auto &score=*auditionGraph_->score;
                    edit.patternPaused=!auditioning_;
                    edit.rate=auditionDevice_?auditionDevice_->sampleRate():48000;
                    edit.pattern.emplace(PendingPatternStart{*rollPreview_,auditionEngine_.loopEnabled(),{},
                        0.,document_.channels[channelIndex_].id});
                    if(!edit.pattern->repeat && !score.patterns.empty()){
                        auto &ids=edit.pattern->selection.emplace();
                        for(const auto &note:score.patterns.front().notes)ids.insert(note.id);
                    }
                }else if(edit.song)edit.rate=device_?device_->sampleRate():48000;
                edit.stopping=joinForStop(StopReason::PlaybackTransition,false);
                if(!edit.stopping)throw std::runtime_error("Cannot modify mixer during recording");
                // Non-borrowed PAT editors can be the only up-to-date copy.
                // Keep the range and the receiver alive until every SDK read
                // succeeds. Never copy a disposable PAT mixer over SONG.
                if(!patternPluginEditors_.empty()){
#ifdef _WIN32
                    if(!edit.inputGuard)edit.inputGuard=std::make_shared<PluginGraphInputGuard>();
#endif
                    closePatternPluginEditors(true,edit.stopping->keepEditor);
                    edit.captures=std::make_shared<StoppedGraphCapture>();
                    for(const auto &[id,plugin]:patternPluginEditors_)
                        if(patternPluginEditor(id)==plugin)edit.captures->add(*plugin);
                }
            }
            if(edit.captures){
                if(!edit.captures->poll())return;
                capturePatternPluginEditors(nullptr,edit.captures.get());
                edit.captures.reset();
            }
            const auto patternScore=edit.pattern && auditionGraph_?auditionGraph_->score:nullptr;
            completeStop(std::move(*edit.stopping),edit.song?&edit.frame:nullptr,StopReason::PlaybackTransition,nullptr);
            edit.stopping.reset();
            if(patternScore){
                // A slow last block may have completed between Hold and Stop.
                edit.frame=auditionEngine_.position();
                edit.pattern->startBeat=TempoMap(*patternScore).beatAt(double(edit.frame)/edit.rate);
            }
            if(device_)device_->holdPlayback(false);
            if(edit.song)rememberStoppedPlayback(edit.frame,edit.rate,renderedTimeline());
            edit.stage=Stage::Apply;
        }
#ifdef _WIN32
        // Don't freeze native windows while the scanner is merely probing.
        if(!edit.inputGuard && (edit.stage==Stage::Rebuild || (edit.stage==Stage::Apply && (edit.apply || edit.incoming))))
            edit.inputGuard=std::make_shared<PluginGraphInputGuard>();
#endif
        if(edit.stage==Stage::Apply && edit.pitchRead && (edit.closeRequested || edit.pitchRead->cancel)){
            if(edit.captures && !edit.captures->drain())return;
            edit.captures.reset();
            edit.stage=Stage::Resume;
        }
        if(edit.stage==Stage::Apply){
            if(edit.pollValidation){
                if(!edit.pollValidation())return;
                edit.pollValidation={};
            }else if(edit.apply || edit.incoming){
                // Capture before mutating the document so Undo includes edits
                // made in the native editor, including the removed effect.
                if(!edit.captures){
                    checkPluginCapture();
                    edit.captures=std::make_shared<StoppedGraphCapture>();
                    if(edit.pitchRead && edit.pitchRead->single){
                        edit.captures->add(*edit.pitchRead->single);
                    }else{
                        engine_.beginStoppedGraphCapture(document_,*edit.captures);
                        if(auditionStateEditable())auditionEngine_.beginStoppedGraphCapture(document_,*edit.captures);
                    }
                }
                if(!edit.captures->poll())return;
                if(edit.pitchRead && edit.pitchRead->single){
                    edit.pitchRead->snapshot=edit.captures->take(*edit.pitchRead->single);
                }else{
                    captureStoppedPluginStates(edit.captures.get());
                    if(edit.pitchRead)edit.pitchRead->snapshot.emplace();
                }
                edit.captures.reset();
                if(edit.incoming){
                    auto &incoming=*edit.incoming;
                    commitPluginImport(incoming.request,incoming.initial);
                    nativeSourceStaging_.retire(std::move(incoming.initial.source));
                    edit.incoming.reset();
                    if(addedAudioPending_ && !beginAddedAudioLoad(true) && edit.modified)edit.failed=true;
                }else edit.apply();
                if(edit.pollValidation)return; // Poll the private instance without recapturing the live graph.
            }else{
                // The scanner and the isolated plugin constructor run off-thread.
                // A later queued import gets its own progress and transport.
                const auto queued=pluginImports_.size();
                if(queued)pollPluginImports();
                if(edit.incoming || (queued && pluginImports_.size()==queued))return;
                if(addedAudioPending_ && !beginAddedAudioLoad())edit.failed=true;
            }
            edit.stage=edit.pitchRead ? Stage::Resume : edit.apply && edit.modified ? Stage::Rebuild : Stage::Load;
        }
        if(edit.stage==Stage::Rebuild){
            // History has already selected its snapshot and stopped playback.
            // Reuse the same graph handoff without saving the outgoing patch
            // over that snapshot or introducing a second history entry.
            auditionGraph_.reset();
            auditionEngine_.releasePrepared(&edit.retiring);
            addedAudioPending_=false;
            if(document_.channels.empty() || !device_){
                engine_.releasePrepared(&edit.retiring);
                preparedDocument_.reset();
                setPreparedRollPlugins();
            }else{
                beginProjectAudioLoad(true);
                if(edit.validatedPreset.source && projectAudioLoad_ && !projectAudioLoad_->initial.source)
                    projectAudioLoad_->initial=std::move(edit.validatedPreset);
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
            if(edit.retiringNative.valid()){
                if(edit.retiringNative.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
                edit.retiringNative.get();
            }
            if(!edit.retiring.empty()){
#ifdef _WIN64
                auto &slot=edit.retiring.back();
                if(auto *thread=slot?directPluginOwner(*slot):nullptr){
                    edit.retiringNative=thread->submit([receiver=std::move(slot)]() mutable {receiver.reset();});
                    edit.retiring.pop_back();
                    return;
                }
#endif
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
            const bool awaitingPattern=edit.pattern && pendingPatternStart_;
            if(awaitingPattern){
                if(edit.closeRequested)pendingPatternStart_.reset();
                else{
                    collectPreviewDevice();
                    pollPatternWarmups();
                }
            }else restoreAudioGraphTransport(edit);
            // Restoring PAT may require a separate native receiver. Keep
            // the exact saved frame and pause flag through the last poll.
            if(edit.pattern && pendingPatternStart_)return;
            // Keep a failed async PAT warmup visible instead of replacing
            // its diagnostic with the earlier mixer status.
            if(!awaitingPattern || rollPreview_){
                if(!edit.appliedStatus.empty())status_=std::move(edit.appliedStatus);
                else if(!edit.modified)status_=std::move(previous);
            }
        }
    }catch(const std::exception &error){
        // A sibling may still be inside getState. Keep all the receivers
        // stopped and poll its completion without blocking the GUI on unwind.
        if(edit.captures && !edit.captureError && !edit.captures->drain()){
            edit.captureError=std::current_exception();
            return;
        }
        edit.captures.reset();
        if(edit.stage==Stage::Pause && edit.stopping){
            auditioning_=false;
            pluginStateUnsaved_=true;
            if(!edit.apply && !edit.incoming && !pluginImportTask_.valid() && !pluginImports_.empty())
                pluginImports_.pop_front();
        }
        if(edit.incoming)nativeSourceStaging_.retire(std::move(edit.incoming->initial.source));
        if(device_)device_->holdPlayback(false);
        if(auditionDevice_)auditionDevice_->holdPlayback(false);
        // A rejected edit leaves the original stopped graph available.
        if(!edit.modified && edit.stage==Stage::Apply){
            edit.stage=Stage::Resume;
            try{
                restoreAudioGraphTransport(edit);
                if(edit.pattern && pendingPatternStart_){
                    // The deferred start needs this edit's paused flag and
                    // exact frame, even when rolling back a rejected change.
                    edit.captureError={};
                    edit.appliedStatus=error.what();
                    return;
                }
            }catch(const std::exception &){}
        }
        status_=error.what();
    }
    nativeSourceStaging_.retire(std::move(edit.validatedPreset.source));
    const bool close=edit.closeRequested;
    auto pitch=std::move(edit.pitchRead);
    audioGraphEdit_.reset();
    if(close)requestProjectAction(ProjectAction::Close);
    else if(pitch){
        // The callback may start a new SDK task. Never publish the sample
        // until the old graph has been released back to its normal owner.
        try{pitch->finish(std::move(pitch->snapshot),pitch->cancel);}
        catch(const std::exception &e){status_=e.what();}
        if(pitch->play && !audioGraphEdit_ && !playing_ && !paused_ && !rollPreview_){
            try{toggleTransport();}
            catch(const std::exception &e){status_=e.what();}
        }
    }
    if(g_)g().requestRedraw(0);
}

void AppShell::drawAudioGraphEdit(){
    using Stage=AudioGraphEdit::Stage;
    auto &edit=*audioGraphEdit_;
    if(!edit.presented && channelIndex_<document_.channels.size() && g().isWindowFront(channelSettingsKey()))
        channelSettingsBeforeLoad_=document_.channels[channelIndex_].id;
    edit.presented=true;
    if(edit.pitchRead && !edit.backdrop.empty() &&
       std::chrono::steady_clock::now()-edit.pitchRead->start<std::chrono::milliseconds(125)){
        g().drawBackdrop(edit.backdrop);
        g().requestRedraw(.004);
        return;
    }
    int percent=0;
    const bool pausing=(edit.song && !edit.paused) || (rollPreview_ && auditioning_);
    const char *stage=pausing?L("Pausing playback..."):L("Preparing changes...");
    if(edit.stage==Stage::Apply){
        percent=15;
        if(edit.captures && edit.captures->size())
            percent+=int(20*edit.captures->completed()/edit.captures->size());
        stage=edit.apply || edit.incoming?L("Saving plugin states..."):L("Loading plugin...");
        if(edit.writingPreset)percent=85;
        else if(edit.pollValidation){percent=35;stage=L("Loading plugin...");}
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
