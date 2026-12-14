// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Paths.h"
#include "LatencyFixture.h"
#include "core/NoteTranspose.h"
#include "core/NoteTimeTransform.h"
#include "core/NotePaste.h"
#include "project/ProjectIO.h"
#include "plugins/PluginHost.h"
#include "ui/AppShell.h"
#include <SDL3/SDL_loadso.h>
#include <algorithm>
#include <fstream>
#include <imgui.h>
#include <iostream>
#include <thread>
#include <chrono>
namespace cw {
struct UiSmoke {
    static void settlePlaybackCompilation(AppShell &app){
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(app.playbackCompileTicket_){
            app.pollPlaybackCompilation();
            if(std::chrono::steady_clock::now()>=until)throw std::runtime_error("Playback compilation did not publish before the test deadline");
            if(app.playbackCompileTicket_)std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    SDL_SharedObject *routingModule=nullptr;
    unsigned (*routingControl)(unsigned)=nullptr;
    static void largeRoll(AppShell &app,bool cache=true,bool mixer=false){
        app.rollPitchCache_=cache;app.showBlackNoteLabels_=app.showWhiteNoteLabels_=true;
        app.stop();app.document_=demoDocument();app.playlistVisible_=false;app.mixerVisible_=mixer;app.automationVisible_=false;
        app.lowMidi_=36;app.highMidi_=84;app.beatWidth_=50;app.channelIndex_=0;app.rollNotation_=AppShell::RollNotation::TwelveTone;app.firstBeat_=0;
        auto &notes=app.document_.patterns[0].notes;notes.clear();notes.reserve(100000);
        for(int i=0;i<100000;++i){Note n;n.id=newId();n.channelId=app.document_.channels[0].id;n.start=Beat::fromDouble(i<5000?double(i%100)*.16:1000+double(i-5000)*.25);n.duration=Beat(1,2);n.pitch.value=standardHz(40+i%40);notes.push_back(std::move(n));}
        notes[0].start=Beat(1);notes[0].pitch.value=standardHz(60);
        app.preparedDocument_.reset();
    }
    void largeRollInput(AppShell &app,int frame,bool multi=false){
        auto &io=ImGui::GetIO();const auto box=app.keyboardBox_;const float py=(box[1]+box[3])/2;
        if(frame==20){original=app.document_;if(multi){app.noteSelection_.clear();for(size_t i=0;i<1000;++i)app.noteSelection_.insert(original.patterns[0].notes[i].id);}io.AddMousePosEvent(box[2]+55,py);io.AddMouseButtonEvent(0,true);}
        if(frame==21){require(app.selected_==original.patterns[0].notes[0].id,"Large roll anchor not selected by mouse");io.AddMousePosEvent(box[2]+105,py);}
        if(frame==22)io.AddMouseButtonEvent(0,false);
        if(frame==25){
            auto expected=original;if(multi){for(size_t i=0;i<1000;++i)expected.patterns[0].notes[i].start=Beat::fromDouble(expected.patterns[0].notes[i].start.value()+1);}else expected.patterns[0].notes[0].start=Beat(2);
            require(app.document_==expected,"Large roll drag changed pitch, timing or other notes");
            app.restoreHistory(false);require(app.document_==original,"Large roll drag not a single undo");app.restoreHistory(true);require(app.document_==expected,"Large roll drag redo differs");
            std::cout<<"Large roll mouse PASS: 100000 notes, one-beat drag, preserved pitch and other notes, single undo/redo\n";
        }
    }
    Document quantizedDocument;
    Beat notePasteCursor;
    void quantizeInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        if (frame == 1) {
            auto &notes = app.document_.patterns[0].notes;
            notes[0].start = Beat::fromDouble(.13);
            notes[0].duration = Beat::fromDouble(.37);
            notes[0].pitch.value = 431.123456;
            notes[1].start = Beat::fromDouble(1.36);
            notes[1].duration = Beat::fromDouble(.41);
            auto other = app.document_.channels[0];
            other.id = newId();
            app.document_.channels.push_back(other);
            auto ghost = notes[0];
            ghost.id = newId();
            ghost.channelId = other.id;
            notes.push_back(ghost);
            app.noteSelection_ = {notes[0].id, notes[1].id, ghost.id};
            app.selected_ = notes[0].id;
            original = app.document_;
            click(app.quantizeButtonBox_);
        }
        if (frame == 2 || frame == 7 || frame == 10 || frame == 13 || frame == 21)
            io.AddMouseButtonEvent(0, false);
        if (frame == 4) {
            require(app.quantizePopupOpen_, "Quantize popup did not open");
            app.quantizeLengths_ = true;
        }
        if (frame == 6)
            click(app.quantizeCancelBox_);
        if (frame == 8)
            require(app.document_ == original, "Preview or cancel modified source");
        if (frame == 9)
            click(app.quantizeButtonBox_);
        if (frame == 11) {
            app.quantizeStrength_ = 50;
            app.quantizeSwing_ = 20;
        }
        if (frame == 12)
            click(app.quantizeApplyBox_);
        if (frame == 14) {
            auto expected = original;
            expected.patterns[0].notes[0].start = Beat::fromDouble(.065);
            expected.patterns[0].notes[0].duration = Beat::fromDouble(.31);
            expected.patterns[0].notes[1].start = Beat::fromDouble(1.33);
            expected.patterns[0].notes[1].duration = Beat::fromDouble(.455);
            require(app.document_ == expected, "Quantize changed pitch or unexpected notes");
            quantizedDocument = app.document_;
            app.restoreHistory(false);
            require(app.document_ == original, "Quantize not a single undo");
            app.restoreHistory(true);
            require(app.document_ == quantizedDocument, "Quantize redo failed");
            auto path = app.user_ / "quantize.cwv";
            saveProject(app.document_, path);
            require(loadProject(path) == app.document_, "Quantize save roundtrip failed");
        }
        if (frame == 17) {
            auto box = app.keyboardBox_;
            io.AddMousePosEvent(box[2] + 200, box[1] + 50);
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_Q, true);
        }
        if (frame == 18) {
            io.AddKeyEvent(ImGuiKey_Q, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
        }
        if (frame == 19)
            require(app.quantizePopupOpen_, "Ctrl Q did not open quantize");
        if (frame == 20)
            click(app.quantizeCancelBox_);
        if (frame == 22) {
            require(app.document_ == quantizedDocument, "Empty selection or cancel changed notes");
            std::cout << "UI QUANTIZE PASS: preview, cancel, starts/lengths, strength/swing, track "
                         "scope, continuous pitch, undo/redo, save, Ctrl Q\n";
        }
        if(frame==23) {original=app.document_;auto &notes=app.document_.patterns[0].notes;app.noteSelection_={notes[0].id,notes[1].id,notes.back().id};click(app.transposeButtonBox_);}
        if(frame==24 || frame==29 || frame==34 || frame==39 || frame==42) io.AddMouseButtonEvent(0,false);
        if(frame==26) {app.transposeSemitones_=1;app.transposeCents_=32;require(app.document_==original,"Transpose preview changed notes");}
        if(frame==28) click(app.transposeApplyBox_);
        if(frame==31) {
            auto &notes=app.document_.patterns[0].notes;auto &before=original.patterns[0].notes;
            require(std::abs(notes[0].pitch.hz(app.document_.referenceHz)/before[0].pitch.hz(original.referenceHz)-std::exp2(132./1200))<1e-12,"GUI transpose pitch incorrect");
            require(notes.back()==before.back() && notes[0].start==before[0].start && notes[0].duration==before[0].duration,"Transpose changed ghost or timing");
            auto shifted=app.document_;app.restoreHistory(false);require(app.document_==original,"Transpose undo failed");app.restoreHistory(true);require(app.document_==shifted,"Transpose redo failed");
            auto path=app.user_/"transposed.cwv";saveProject(app.document_,path);require(loadProject(path)==app.document_,"Transpose GUI save failed");original=app.document_;
        }
        if(frame==33) {app.selected_=app.document_.patterns[0].notes[0].id;click(app.transposeButtonBox_);}
        if(frame==36) app.transposeCents_=101;
        if(frame==38) click(app.transposeApplyBox_);
        if(frame==41) {require(app.document_==original,"Invalid transpose changed notes");click(app.transposeCancelBox_);}
        if(frame==44) {require(app.document_==original,"Transpose cancel changed notes");std::cout<<"UI transpose PASS: preview, selected-track scope, apply, undo/redo, save and invalid/cancel\n";}
        if(frame==45) {original=app.document_;auto &notes=app.document_.patterns[0].notes;app.noteSelection_={notes[0].id,notes[1].id,notes.back().id};click(app.velocityAdjustBox_);}
        if(frame==46 || frame==51 || frame==56 || frame==61 || frame==64) io.AddMouseButtonEvent(0,false);
        if(frame==48) {app.velocityAdjustMode_=1;app.velocityAdjustPercent_=50;require(app.document_==original,"Velocity preview changed notes");}
        if(frame==50) click(app.velocityAdjustApplyBox_);
        if(frame==53) {
            auto expected=original;expected.patterns[0].notes[0].velocity*=.5;expected.patterns[0].notes[1].velocity*=.5;
            require(app.document_==expected,"Velocity changed unexpected note data");
            app.restoreHistory(false);require(app.document_==original,"Velocity undo failed");app.restoreHistory(true);require(app.document_==expected,"Velocity redo failed");
            auto path=app.user_/"velocity-notes.cwv";saveProject(app.document_,path);require(loadProject(path)==app.document_,"Velocity GUI save failed");original=app.document_;
        }
        if(frame==55) {app.selected_=app.document_.patterns[0].notes[0].id;click(app.velocityAdjustBox_);}
        if(frame==58) app.velocityAdjustPercent_=-1;
        if(frame==60) click(app.velocityAdjustApplyBox_);
        if(frame==63) {require(app.document_==original,"Invalid velocity changed notes");click(app.velocityAdjustCancelBox_);}
        if(frame==66) {require(app.document_==original,"Velocity cancel changed notes");std::cout<<"UI velocity PASS: preview, scaling, track scope, undo/redo, save and invalid/cancel\n";}
        auto rollKey = [&](ImGuiKey key, bool down, ImGuiKey modifier = ImGuiKey_None) {
            auto box=app.keyboardBox_;io.AddMousePosEvent(box[2]+200,box[1]+50);
            if(modifier!=ImGuiKey_None) io.AddKeyEvent(modifier,down);
            io.AddKeyEvent(key,down);
        };
        if(frame==68) {original=app.document_;auto &notes=app.document_.patterns[0].notes;app.noteSelection_={notes[0].id,notes[1].id,notes.back().id};rollKey(ImGuiKey_UpArrow,true);}
        if(frame==69) rollKey(ImGuiKey_UpArrow,false);
        if(frame==71) {
            auto expected=original;transposeNotes(expected.patterns[0],app.noteSelection_,app.document_.channels[0].id,100,expected.referenceHz);
            require(app.document_==expected,"Arrow transpose altered pitch or scope incorrectly");
            app.restoreHistory(false);require(app.document_==original,"Arrow transpose undo failed");
            app.restoreHistory(true);require(app.document_==expected,"Arrow transpose redo failed");original=expected;
            auto &notes=app.document_.patterns[0].notes;app.noteSelection_={notes[0].id,notes[1].id,notes.back().id};
            rollKey(ImGuiKey_DownArrow,true,ImGuiMod_Shift);
        }
        if(frame==72) rollKey(ImGuiKey_DownArrow,false,ImGuiMod_Shift);
        if(frame==74) {
            auto expected=original;transposeNotes(expected.patterns[0],app.noteSelection_,app.document_.channels[0].id,-1200,expected.referenceHz);
            require(app.document_==expected,"Shift arrow octave failed");original=expected;
            rollKey(ImGuiKey_UpArrow,true,ImGuiMod_Ctrl);
        }
        if(frame==75) rollKey(ImGuiKey_UpArrow,false,ImGuiMod_Ctrl);
        if(frame==77) {
            auto expected=original;transposeNotes(expected.patterns[0],app.noteSelection_,app.document_.channels[0].id,1,expected.referenceHz);
            require(app.document_==expected,"Ctrl arrow cent failed");original=expected;
            auto path=app.user_/"keyboard-transpose.cwv";saveProject(app.document_,path);require(loadProject(path)==expected,"Keyboard transpose save failed");
            click(app.transposeButtonBox_);
        }
        if(frame==78) io.AddMouseButtonEvent(0,false);
        if(frame==80) rollKey(ImGuiKey_UpArrow,true);
        if(frame==81) rollKey(ImGuiKey_UpArrow,false);
        if(frame==83) {require(app.document_==original,"Popup leaked transpose shortcut");click(app.transposeCancelBox_);}
        if(frame==84) io.AddMouseButtonEvent(0,false);
        if(frame==86) {
            app.noteSelection_.clear();app.selected_.clear();rollKey(ImGuiKey_DownArrow,true);
        }
        if(frame==87) rollKey(ImGuiKey_DownArrow,false);
        if(frame==89) {require(app.document_==original,"Empty selection changed notes");std::cout<<"UI keyboard transpose PASS: semitone, octave, cent, track scope, undo/redo, save, popup and empty selection\n";}
        if(frame==91) {
            original=app.document_;auto &notes=app.document_.patterns[0].notes;
            app.noteSelection_={notes[0].id,notes[1].id,notes.back().id};rollKey(ImGuiKey_D,true,ImGuiMod_Ctrl);
        }
        if(frame==92) rollKey(ImGuiKey_D,false,ImGuiMod_Ctrl);
        if(frame==94) {
            auto &p=app.document_.patterns[0];const auto &source=original.patterns[0];
            require(p.notes.size()==source.notes.size()+2,"Ctrl D duplicated wrong number of notes");
            double first=std::min(source.notes[0].start.value(),source.notes[1].start.value());
            double last=std::max(source.notes[0].start.value()+source.notes[0].duration.value(),source.notes[1].start.value()+source.notes[1].duration.value());
            for(int i=0;i<2;++i) {auto expected=source.notes[i];expected.id=p.notes[source.notes.size()+i].id;expected.start=Beat::fromDouble(source.notes[i].start.value()+last-first);require(p.notes[source.notes.size()+i]==expected,"Repeat changed properties or spacing");require(app.noteSelection_.contains(expected.id),"Repeat did not select copies");}
            auto repeated=app.document_;app.restoreHistory(false);require(app.document_==original,"Repeat undo failed");app.restoreHistory(true);require(app.document_==repeated,"Repeat redo failed");
            auto path=app.user_/"repeat-notes.cwv";saveProject(app.document_,path);require(loadProject(path)==repeated,"Repeat save failed");
            original=app.document_;app.noteSelection_.clear();app.selected_=app.document_.patterns[0].notes.back().id;click(app.duplicateNotesBox_);
        }
        if(frame==95) io.AddMouseButtonEvent(0,false);
        if(frame==97) {require(app.document_.patterns[0].notes.size()==original.patterns[0].notes.size()+1,"Repeat button single-note fallback failed");original=app.document_;app.noteSelection_.clear();app.selected_.clear();rollKey(ImGuiKey_D,true,ImGuiMod_Ctrl);}
        if(frame==98) rollKey(ImGuiKey_D,false,ImGuiMod_Ctrl);
        if(frame==100) {require(app.document_==original,"Empty repeat changed document");std::cout<<"UI repeat PASS: Ctrl D, exact selection span, track scope, selected copies, undo/redo, save, button and empty selection\n";}
        if(frame==102) {original=app.document_;auto &notes=app.document_.patterns[0].notes;app.noteSelection_={notes[0].id,notes[1].id};for(const auto &n:notes) if(n.channelId!=app.document_.channels[0].id) app.noteSelection_.insert(n.id);app.selected_=notes[0].id;click(app.noteTimeBox_);}
        if(frame==103 || frame==109 || frame==114 || frame==119 || frame==122) io.AddMouseButtonEvent(0,false);
        if(frame==105) {app.noteTimeStart_=4;app.noteTimeNumerator_=1;app.noteTimeDenominator_=2;require(app.document_==original,"Time transform preview changed notes");}
        if(frame==108) click(app.noteTimeApplyBox_);
        if(frame==111) {
            auto expected=original;transformNoteTimes(expected.patterns[0],app.noteSelection_,app.document_.channels[0].id,Beat(4),Beat(1,2),true);
            require(app.document_==expected,"Time transform GUI changed unexpected properties");
            app.restoreHistory(false);require(app.document_==original,"Time transform undo failed");app.restoreHistory(true);require(app.document_==expected,"Time transform redo failed");
            auto path=app.user_/"time-transform.cwv";saveProject(app.document_,path);require(loadProject(path)==expected,"Time transform save failed");original=app.document_;
        }
        if(frame==113) {app.noteSelection_.clear();app.selected_=app.document_.patterns[0].notes[0].id;click(app.noteTimeBox_);}
        if(frame==116) app.noteTimeDenominator_=0;
        if(frame==118) click(app.noteTimeApplyBox_);
        if(frame==121) {require(app.document_==original,"Invalid time transform changed notes");click(app.noteTimeCancelBox_);}
        if(frame==124) {require(app.document_==original,"Time transform cancel changed notes");std::cout<<"UI note time PASS: preview, scale and offset, track scope, undo/redo, save and invalid/cancel\n";}
        if(frame==133 || frame==138) {
            for(auto box:{app.languageBox_,app.themeBox_,app.metronomeBox_}) {
                require(box[0]>=0 && box[2]<=io.DisplaySize.x && box[3]<=app.transportHeight_,"Transport control clipped at viewport width");
            }
            for(auto box:{app.quantizeButtonBox_,app.transposeButtonBox_,app.velocityAdjustBox_,app.duplicateNotesBox_,app.noteTimeBox_})
                require(box[0]>=272 && box[2]<=io.DisplaySize.x,"Roll tool clipped in narrow window");
            require(app.keyboardBox_[3]+70<=app.rollDropBox_[3],"Velocity area clipped after toolbar wrapping");
            require(app.keyboardBox_[1]>=app.transportHeight_,"Roll overlapped wrapped transport");
            require(app.document_==original,"Viewport resize changed document");
            if(frame==138) std::cout<<"UI toolbar PASS: narrow and restored widths, visible language/theme/metronome, workspace offset and unchanged document\n";
        }
        if(frame==140) {original=app.document_;auto &notes=app.document_.patterns[0].notes;app.noteSelection_={notes[0].id,notes[1].id};for(const auto &n:notes) if(n.channelId!=app.document_.channels[0].id) app.noteSelection_.insert(n.id);app.selected_=notes[0].id;rollKey(ImGuiKey_C,true,ImGuiMod_Ctrl);}
        if(frame==141) rollKey(ImGuiKey_C,false,ImGuiMod_Ctrl);
        if(frame==143) {require(app.noteClipboard_.size()==2,"Copy included ghost notes");app.channelIndex_=1;rollKey(ImGuiKey_V,true,ImGuiMod_Ctrl);}
        if(frame==144) rollKey(ImGuiKey_V,false,ImGuiMod_Ctrl);
        if(frame==146) {
            auto expected=original;auto clipboard=app.noteClipboard_;
            double at=std::round((app.firstBeat_+200/app.beatWidth_)*app.snapDivision_/4)*4/app.snapDivision_;
            pasteNotes(expected.patterns[0],clipboard,app.document_.channels[1].id,Beat::fromDouble(at));
            const auto offset=original.patterns[0].notes.size();
            for(std::size_t i=offset;i<expected.patterns[0].notes.size();++i) expected.patterns[0].notes[i].id=app.document_.patterns[0].notes[i].id;
            require(app.document_==expected,"Cross-track paste changed spacing or note data");
            app.restoreHistory(false);require(app.document_==original,"Paste undo failed");app.restoreHistory(true);require(app.document_==expected,"Paste redo failed");
            auto path=app.user_/"paste-notes.cwv";saveProject(app.document_,path);require(loadProject(path)==expected,"Paste GUI roundtrip failed");
            std::cout<<"UI paste PASS: copy scope, target track, relative timing, undo/redo and save\n";
        }
        if(frame==148) {
            original=app.document_;app.channelIndex_=0;auto &notes=app.document_.patterns[0].notes;
            app.noteSelection_={notes[0].id,notes[1].id};for(const auto &n:notes) if(n.channelId!=app.document_.channels[0].id) app.noteSelection_.insert(n.id);
            app.selected_=notes[0].id;rollKey(ImGuiKey_X,true,ImGuiMod_Ctrl);
        }
        if(frame==149) rollKey(ImGuiKey_X,false,ImGuiMod_Ctrl);
        if(frame==151) {
            auto expected=original;auto id0=expected.patterns[0].notes[0].id,id1=expected.patterns[0].notes[1].id;
            std::erase_if(expected.patterns[0].notes,[&](const auto &n){return n.id==id0 || n.id==id1;});
            require(app.document_==expected && app.noteClipboard_.size()==2,"Cut altered ghost notes or wrong selection");
            app.restoreHistory(false);require(app.document_==original,"Cut undo failed");app.restoreHistory(true);require(app.document_==expected,"Cut redo failed");
            auto path=app.user_/"cut-notes.cwv";saveProject(app.document_,path);require(loadProject(path)==expected,"Cut save failed");
            original=expected;app.channelIndex_=1;rollKey(ImGuiKey_V,true,ImGuiMod_Ctrl);
        }
        if(frame==152) rollKey(ImGuiKey_V,false,ImGuiMod_Ctrl);
        if(frame==154) {
            require(app.document_.patterns[0].notes.size()==original.patterns[0].notes.size()+2,"Cut clipboard could not paste across tracks");
            app.restoreHistory(false);require(app.document_==original,"Cut paste undo failed");original=app.document_;
            app.noteSelection_.clear();app.selected_.clear();rollKey(ImGuiKey_X,true,ImGuiMod_Ctrl);
        }
        if(frame==155) rollKey(ImGuiKey_X,false,ImGuiMod_Ctrl);
        if(frame==157) {require(app.document_==original && app.noteClipboard_.size()==2,"Empty cut changed document or discarded clipboard");std::cout<<"UI cut PASS: current track, ghosts preserved, clipboard paste, undo/redo, save and empty selection\n";}
        if(frame==159) {original=app.document_;app.channelIndex_=0;app.noteSelection_.clear();app.selected_=app.document_.patterns[0].notes[0].id;rollKey(ImGuiKey_I,true,ImGuiMod_Ctrl);}
        if(frame==160) rollKey(ImGuiKey_I,false,ImGuiMod_Ctrl);
        if(frame==162) {
            std::unordered_set<std::string> expected;for(const auto &n:original.patterns[0].notes) if(n.channelId==original.channels[0].id && n.id!=original.patterns[0].notes[0].id) expected.insert(n.id);
            require(app.noteSelection_==expected && (expected.empty() ? app.selected_.empty() : expected.contains(app.selected_)),"Invert selected wrong scope or stale anchor");
            rollKey(ImGuiKey_A,true,ImGuiMod_Ctrl);
        }
        if(frame==163) rollKey(ImGuiKey_A,false,ImGuiMod_Ctrl);
        if(frame==165) {for(const auto &n:original.patterns[0].notes) require(app.noteSelection_.contains(n.id)==(n.channelId==original.channels[0].id),"Select all included ghost or missed note");rollKey(ImGuiKey_I,true,ImGuiMod_Ctrl);}
        if(frame==166) rollKey(ImGuiKey_I,false,ImGuiMod_Ctrl);
        if(frame==168) {require(app.noteSelection_.empty() && app.selected_.empty(),"Invert all left a stale single selection");rollKey(ImGuiKey_A,true,ImGuiMod_Ctrl);}
        if(frame==169) rollKey(ImGuiKey_A,false,ImGuiMod_Ctrl);
        if(frame==171) rollKey(ImGuiKey_Escape,true);
        if(frame==172) rollKey(ImGuiKey_Escape,false);
        if(frame==174) {require(app.noteSelection_.empty() && app.selected_.empty() && app.document_==original,"Escape selection clear changed data or left anchor");std::cout<<"UI selection PASS: invert single fallback, select all track scope, invert all, escape and unchanged document\n";}
        if(frame==176) {
            original=app.document_;app.seekBeat_=7.25;
            io.AddKeyEvent(ImGuiMod_Shift,true);rollKey(ImGuiKey_V,true,ImGuiMod_Ctrl);
        }
        if(frame==177) {rollKey(ImGuiKey_V,false,ImGuiMod_Ctrl);io.AddKeyEvent(ImGuiMod_Shift,false);}
        if(frame==179) {
            auto expected=original;pasteNotes(expected.patterns[0],app.noteClipboard_,app.document_.channels[0].id,Beat(29,4));
            for(std::size_t i=original.patterns[0].notes.size();i<expected.patterns[0].notes.size();++i) expected.patterns[0].notes[i].id=app.document_.patterns[0].notes[i].id;
            require(app.document_==expected,"Cursor paste ignored cursor or changed spacing");
            app.restoreHistory(false);require(app.document_==original,"Cursor paste undo failed");app.restoreHistory(true);require(app.document_==expected,"Cursor paste redo failed");
            auto path=app.user_/"cursor-paste-notes.cwv";saveProject(app.document_,path);require(loadProject(path)==expected,"Cursor paste save failed");
            std::cout<<"UI cursor paste PASS: playback cursor position, independent mouse location, preserved spacing, undo/redo and save\n";
        }
        if(frame==181) {
            app.seekBeat_=2;app.play();std::vector<float> audio(48000);app.engine_.process(audio.data(),24000);app.toggleTransport();
            require(app.paused_,"Cursor paste setup did not pause");notePasteCursor=Beat::fromDouble(app.playbackBeat());require(notePasteCursor.value()>2,"Playback cursor did not advance");
            original=app.document_;io.AddKeyEvent(ImGuiMod_Shift,true);rollKey(ImGuiKey_V,true,ImGuiMod_Ctrl);
        }
        if(frame==182) {rollKey(ImGuiKey_V,false,ImGuiMod_Ctrl);io.AddKeyEvent(ImGuiMod_Shift,false);}
        if(frame==184) {
            auto expected=original;pasteNotes(expected.patterns[0],app.noteClipboard_,app.document_.channels[0].id,notePasteCursor);
            for(std::size_t i=original.patterns[0].notes.size();i<expected.patterns[0].notes.size();++i) expected.patterns[0].notes[i].id=app.document_.patterns[0].notes[i].id;
            require(app.document_==expected,"Paused cursor paste used old seek position");
            app.stop();std::cout<<"UI paused cursor paste PASS: current transport cursor rather than old seek origin\n";
        }
        if(frame==186) {
            original=app.document_;app.channelIndex_=0;auto &notes=app.document_.patterns[0].notes;
            app.noteSelection_={notes[0].id};for(const auto &n:notes) if(n.channelId!=original.channels[0].id) app.noteSelection_.insert(n.id);
            app.selected_=notes[1].id;rollKey(ImGuiKey_C,true,ImGuiMod_Ctrl);
        }
        if(frame==187) rollKey(ImGuiKey_C,false,ImGuiMod_Ctrl);
        if(frame==189) {require(app.noteClipboard_.size()==1 && app.noteClipboard_[0].id==original.patterns[0].notes[0].id,"Copy included stale single anchor");rollKey(ImGuiKey_Delete,true);}
        if(frame==190) rollKey(ImGuiKey_Delete,false);
        if(frame==192) {
            auto expected=original;const auto id=expected.patterns[0].notes[0].id;std::erase_if(expected.patterns[0].notes,[&](const auto &n){return n.id==id;});
            require(app.document_==expected,"Delete included stale anchor or ghost");app.restoreHistory(false);require(app.document_==original,"Scoped delete undo failed");app.restoreHistory(true);require(app.document_==expected,"Scoped delete redo failed");app.restoreHistory(false);
            app.noteSelection_={id};app.selected_=app.document_.patterns[0].notes[1].id;rollKey(ImGuiKey_X,true,ImGuiMod_Ctrl);
        }
        if(frame==193) rollKey(ImGuiKey_X,false,ImGuiMod_Ctrl);
        if(frame==195) {
            auto expected=original;const auto id=expected.patterns[0].notes[0].id;std::erase_if(expected.patterns[0].notes,[&](const auto &n){return n.id==id;});
            require(app.document_==expected && app.noteClipboard_.size()==1,"Cut included stale anchor");std::cout<<"UI effective selection PASS: multi-selection excludes stale anchor for copy, delete and cut; ghost scope and undo/redo\n";
        }
        if(frame==197) {original=app.document_;app.seekBeat_=6;app.firstBeat_=5;rollKey(ImGuiKey_Home,true);}
        if(frame==198) rollKey(ImGuiKey_Home,false);
        if(frame==200) {require(app.seekBeat_==0 && app.firstBeat_==0 && !app.playing_ && app.document_==original,"Home failed stopped cursor/view reset");app.seekBeat_=3;app.play();std::vector<float> audio(48000);app.engine_.process(audio.data(),24000);rollKey(ImGuiKey_Home,true);}
        if(frame==201) rollKey(ImGuiKey_Home,false);
        if(frame==203) {require(app.playing_ && app.seekBeat_==0 && app.engine_.position()==0 && app.document_==original,"Home failed playing cursor reset/resume");app.stop();std::cout<<"UI Home PASS: stopped and playing cursor reset, view reset, preserved document\n";}
        if(frame==205) {app.seekBeat_=2;app.play();rollKey(ImGuiKey_End,true);}
        if(frame==206) rollKey(ImGuiKey_End,false);
        if(frame==208) {
            double end=8;for(const auto &c:original.clips) end=std::max(end,c.start.value()+c.length.value());
            require(!app.playing_ && !app.paused_ && app.seekBeat_==end && app.firstBeat_>=0 && app.firstBeat_<end && app.document_==original,"End failed stop/location/document preservation");
            rollKey(ImGuiKey_Home,true);
        }
        if(frame==209) rollKey(ImGuiKey_Home,false);
        if(frame==211) {require(!app.playing_ && app.seekBeat_==0 && app.firstBeat_==0 && app.document_==original,"Home after End failed");std::cout<<"UI End PASS: stopped at arrangement end, view positioned, Home returns, preserved document\n";}
        if(frame==215) {io.AddMousePosEvent(0,0);io.AddMouseButtonEvent(0,true);}
        if(frame==216) {
            original=app.document_;app.dragBefore_=original;app.channelIndex_=0;
            auto &notes=app.document_.patterns[0].notes;
            auto dragAnchor=std::find_if(notes.begin(),notes.end(),[&](const auto &n){return n.channelId==original.channels[0].id;});
            require(dragAnchor!=notes.end(),"Drag fixture missing current note");
            app.selected_=dragAnchor->id;app.noteSelection_.clear();for(const auto &n:notes) app.noteSelection_.insert(n.id);
            app.dragStart_=dragAnchor->start;app.dragDuration_=dragAnchor->duration;app.dragHz_=dragAnchor->pitch.hz(original.referenceHz);
            app.dragX_=app.keyboardBox_[2]+100;app.dragY_=app.keyboardBox_[1]+100;app.dragging_=true;app.resizing_=true;
            io.AddMousePosEvent(app.dragX_+app.beatWidth_,app.dragY_);
        }
        if(frame==218) io.AddMouseButtonEvent(0,false);
        if(frame==220) {
            require(app.document_!=original,"Resize fixture did not modify current notes");
            for(const auto &n:original.patterns[0].notes) if(n.channelId!=original.channels[0].id) {
                auto found=std::find_if(app.document_.patterns[0].notes.begin(),app.document_.patterns[0].notes.end(),[&](const auto &now){return now.id==n.id;});
                require(found!=app.document_.patterns[0].notes.end() && *found==n,"Resize changed ghost note");
            }
            auto resized=app.document_;app.restoreHistory(false);require(app.document_==original,"Scoped resize undo failed");app.restoreHistory(true);require(app.document_==resized,"Scoped resize redo failed");
            std::cout<<"UI scoped resize PASS: current track changed, ghost preserved, undo/redo\n";
        }
        if(frame==224) {io.AddMousePosEvent(0,0);io.AddMouseButtonEvent(0,true);}
        if(frame==225) {
            original=app.document_;app.dragBefore_=original;app.channelIndex_=0;
            auto &notes=app.document_.patterns[0].notes;
            auto dragAnchor=std::find_if(notes.begin(),notes.end(),[&](const auto &n){return n.channelId==original.channels[0].id;});
            require(dragAnchor!=notes.end(),"Move fixture missing note");
            app.selected_=dragAnchor->id;app.noteSelection_.clear();for(const auto &n:notes) app.noteSelection_.insert(n.id);
            app.dragStart_=dragAnchor->start;app.dragDuration_=dragAnchor->duration;app.dragHz_=dragAnchor->pitch.hz(original.referenceHz);
            app.dragX_=app.keyboardBox_[2]+100;app.dragY_=app.keyboardBox_[1]+100;app.dragging_=true;app.resizing_=false;
            io.AddMousePosEvent(app.dragX_+app.beatWidth_,app.dragY_);
        }
        if(frame==226) io.AddMousePosEvent(app.dragX_+app.beatWidth_,app.dragY_-20);
        if(frame==227) {
            require(app.selectedNote()->pitch!=std::find_if(original.patterns[0].notes.begin(),original.patterns[0].notes.end(),[&](const auto &n){return n.id==app.selected_;})->pitch,"Vertical drag fixture did not change pitch");
            io.AddMousePosEvent(app.dragX_+app.beatWidth_,app.dragY_);
        }
        if(frame==228) io.AddMouseButtonEvent(0,false);
        if(frame==229) {
            require(app.document_!=original,"Horizontal move did not edit time");
            for(const auto &n:original.patterns[0].notes) {
                auto found=std::find_if(app.document_.patterns[0].notes.begin(),app.document_.patterns[0].notes.end(),[&](const auto &now){return now.id==n.id;});
                require(found!=app.document_.patterns[0].notes.end() && found->pitch==n.pitch,"Horizontal move changed pitch");
                if(n.channelId!=original.channels[0].id) require(*found==n,"Horizontal move changed ghost");
            }
            auto moved=app.document_;app.restoreHistory(false);require(app.document_==original,"Horizontal move undo failed");app.restoreHistory(true);require(app.document_==moved,"Horizontal move redo failed");
            auto path=app.user_/"horizontal-move.cwv";saveProject(app.document_,path);require(loadProject(path)==moved,"Horizontal move roundtrip failed");
            std::cout<<"UI horizontal move PASS: preserved pitch and ghosts, undo/redo and save\n";
        }
        if(frame==234) {
            app.stop();app.document_=demoDocument();app.document_.channels[0].kind="clap";
            app.document_.channels[0].asset=pathToUtf8(app.base_/"CentweaveTestSynth.clap");
            app.preparedDocument_.reset();app.seekBeat_=1;app.play();
            app.engine_.instrument(0)->setParameter(0,.73);std::vector<float> audio(48000);app.engine_.process(audio.data(),24000);
            notePasteCursor=Beat::fromDouble(app.playbackBeat());
        }
        if(frame==235) {
            auto *module=SDL_LoadObject(pathToUtf8(app.base_/"CentweaveTestSynth.clap").c_str());
            require(module!=nullptr,"UI restart fixture module missing");
            auto request=reinterpret_cast<bool (*)(bool)>(SDL_LoadFunction(module,"cw_test_restart"));
            require(request && request(false),"UI restart fixture request failed");SDL_UnloadObject(module);
        }
        if(frame==237) {
            require(!app.playing_ && !app.paused_ && !app.preparedDocument_,"Plugin request did not stop/invalidate playback");
            require(std::abs(app.seekBeat_-notePasteCursor.value())<1e-6,"Plugin restart lost cursor");
            require(!app.document_.channels[0].pluginState.empty(),"Plugin restart lost state capture");
            app.play();
        }
        if(frame==239) {
            require(app.playing_ && app.preparedDocument_ && app.engine_.latencyFrames()==64,"Plugin restart rebuild failed");
            require(std::abs(app.engine_.instrument(0)->parameters()[0].value-.73)<1e-12,"Plugin restart lost parameter");
            app.stop();std::cout<<"UI plugin restart PASS: stop, cursor, state, next-play rebuild and latency\n";
        }
        if(frame==243) {
            original=app.document_;app.seekBeat_=2;app.preparedDocument_.reset();app.play();
            auto *module=SDL_LoadObject(pathToUtf8(app.base_/"CentweaveTestSynth.clap").c_str());
            require(module!=nullptr,"UI failure fixture missing");
            auto control=reinterpret_cast<unsigned (*)(unsigned)>(SDL_LoadFunction(module,"cw_test_render"));require(control!=nullptr,"UI failure export missing");
            control(384);std::array<float,512> audio{};app.engine_.process(audio.data(),256);
            notePasteCursor=Beat::fromDouble(app.playbackBeat());control(0);SDL_UnloadObject(module);
        }
        if(frame==245) {
            require(!app.playing_ && !app.paused_ && !app.preparedDocument_,"Plugin failure did not stop/invalidate");
            require(app.status_=="Plugin processing failed. Playback stopped.","Concurrent restart overwrote processing error");
            require(!app.engine_.takePluginRestartRequest() && app.document_==original && std::abs(app.seekBeat_-notePasteCursor.value())<1e-6,"Failure lost cursor/document or left restart");
            app.play();std::array<float,512> audio{};app.engine_.process(audio.data(),256);
            require(app.playing_ && !app.engine_.takePluginProcessingError(),"Playback retry failed after plugin error");
        }
        if(frame==247) {app.stop();std::cout<<"UI plugin error PASS: refused start stops, error priority, cursor/document preserved, retry\n";}
        if(frame==251) {
            app.pluginStateUnsaved_=false;app.preparedDocument_.reset();app.play();
            auto *module=SDL_LoadObject(pathToUtf8(app.base_/"CentweaveTestSynth.clap").c_str());require(module!=nullptr,"Dirty UI fixture missing");
            auto control=reinterpret_cast<unsigned (*)(unsigned)>(SDL_LoadFunction(module,"cw_test_render"));require(control!=nullptr,"Dirty UI export missing");
            control(1024);std::array<float,512> audio{};app.engine_.process(audio.data(),256);control(0);SDL_UnloadObject(module);
        }
        if(frame==253) {
            require(app.pluginStateUnsaved_,"Plugin change missing unsaved indicator");
            require(!app.engine_.takePluginStateDirty(),"GUI failed to consume dirty notification");
            bool failed=false;try{app.saveTo(app.user_/"missing-save-parent"/"state.cwv");}catch(const std::exception &){failed=true;}
            require(failed && app.pluginStateUnsaved_,"Failed save cleared plugin dirty indicator");
            auto path=app.user_/"plugin-dirty-ui.cwv";app.saveTo(path);
            require(!app.pluginStateUnsaved_ && loadProject(path)==app.document_,"Saved plugin state differs or dirty indicator retained");
            auto restored=makeClap(app.base_/"CentweaveTestSynth.clap",48000,0);
            restorePluginState(*restored,app.document_.channels[0].pluginState);
            require(std::abs(restored->parameters()[0].value-.63)<1e-12,"GUI save lost plugin changed value");
            app.stop();std::cout<<"UI plugin dirty PASS: indicator, failed save retained, successful save cleared, state restored\n";
        }
        if(frame==259) {
            app.history_=History{};app.saveTo(app.user_/"save-baseline-ui.cwv");
            require(!app.hasUnsavedChanges(),"Successful save did not set clean baseline");
            auto before=app.document_;app.document_.patterns[0].notes[0].velocity=.321;app.changed(before);
            require(app.hasUnsavedChanges(),"Note edit or recovery save lost dirty state");
            app.restoreHistory(false);require(!app.hasUnsavedChanges(),"Undo to saved baseline stayed dirty");
            app.restoreHistory(true);require(app.hasUnsavedChanges(),"Redo edit failed to restore dirty state");
            bool failed=false;try{app.saveTo(app.user_/"missing-save-parent"/"baseline.cwv");}catch(const std::exception &){failed=true;}
            require(failed && app.hasUnsavedChanges(),"Failed save advanced baseline");
            app.saveTo(app.user_/"save-baseline-ui.cwv");require(!app.hasUnsavedChanges(),"Second save stayed dirty");
            before=app.document_;app.document_.mixer[0].gain=.42;app.changed(before);
            require(app.hasUnsavedChanges(),"Mixer edit missing dirty state");
            app.restoreHistory(false);require(!app.hasUnsavedChanges(),"Mixer undo failed saved baseline");
            app.pluginStateUnsaved_=true;app.refreshSaveState();require(app.hasUnsavedChanges(),"Document baseline cleared independent plugin changes");
            app.saveTo(app.user_/"save-baseline-ui.cwv");require(!app.hasUnsavedChanges(),"Plugin save did not clean unified indicator");
            std::cout<<"UI saved baseline PASS: note/mixer edits, undo/redo, recovery, failed save, successful save and plugin dirty\n";
        }
        if(frame==267) {
            original=app.document_;auto before=app.document_;app.document_.patterns[0].notes[0].velocity=.456;app.changed(before);
            original=app.document_;app.requestProjectAction(AppShell::ProjectAction::New);
            require(app.document_==original && app.pendingProjectAction_==AppShell::ProjectAction::New,"Dirty replacement bypassed guard");
        }
        if(frame==269) {require(app.cancelChangesBox_[2]>app.cancelChangesBox_[0],"Guard modal not drawn");click(app.cancelChangesBox_);}
        if(frame==270) io.AddMouseButtonEvent(0,false);
        if(frame==272) {
            require(app.pendingProjectAction_==AppShell::ProjectAction::None && app.document_==original && app.hasUnsavedChanges(),"Cancel guard changed project");
            app.requestProjectAction(AppShell::ProjectAction::Demo);
            bool failed=false;try{app.resolveProjectAction(AppShell::SaveChoice::Save,app.user_/"missing-save-parent"/"guard.cwv");}catch(const std::exception &){failed=true;}
            require(failed && app.document_==original && app.pendingProjectAction_==AppShell::ProjectAction::Demo,"Failed save replaced project");
            app.resolveProjectAction(AppShell::SaveChoice::Save,app.user_/"guard-saved.cwv");
            require(loadProject(app.user_/"guard-saved.cwv")==original && !app.savedDocument_ && app.document_.channels[0].kind=="sf2","Save before replacement lost project");
            auto demo=app.document_;app.requestClose();require(!app.closeApproved(),"Dirty close bypassed guard");
            app.resolveProjectAction(AppShell::SaveChoice::Cancel);require(!app.closeApproved() && app.document_==demo,"Cancel close changed project");
            app.requestClose();app.resolveProjectAction(AppShell::SaveChoice::Discard);
            require(app.closeApproved() && app.document_==demo,"Discard close failed approval");app.closeApproved_=false;
            app.requestProjectAction(AppShell::ProjectAction::Open,app.user_/"guard-saved.cwv");
            app.resolveProjectAction(AppShell::SaveChoice::Discard);
            require(app.document_==original && !app.hasUnsavedChanges(),"Discard/open failed saved baseline");
            std::cout<<"UI project guard PASS: modal cancel, failed save, save before replace, close cancel, discard/open\n";
        }
        if(frame==279) {
            app.ensurePluginPreview();auto *plugin=app.engine_.instrument(0);require(plugin!=nullptr,"Immediate save UI plugin missing");
            plugin->setParameter(0,.84);app.pluginStateUnsaved_=true;
            auto path=app.user_/"immediate-plugin-save.cwv";app.saveTo(path);
            require(!app.hasUnsavedChanges(),"Immediate save did not clear dirty baseline");
            auto restored=makeClap(app.base_/"CentweaveTestSynth.clap",48000,0);
            restorePluginState(*restored,loadProject(path).channels[0].pluginState);
            require(std::abs(restored->parameters()[0].value-.84)<1e-12,"Immediate GUI save lost pending parameter");
            app.stop();std::cout<<"UI immediate plugin save PASS: queued parameter flushed, restored value and clean baseline\n";
        }
        if(frame==287) {
            auto path=std::filesystem::path(L"D:/Tools/Lovely Composer 2.0.0/app/lovely-vst/dist/RasterTone.vst3");
            if(std::filesystem::exists(path)) {
                app.stop();app.document_.channels[0].kind="vst3";app.document_.channels[0].asset=pathToUtf8(path);app.document_.channels[0].pluginState.clear();app.preparedDocument_.reset();
                app.ensurePluginPreview();app.saveTo(app.user_/"vst3-dirty-ui.cwv");require(!app.hasUnsavedChanges(),"VST3 initial clean baseline failed");
                auto *plugin=app.engine_.instrument(0);auto params=plugin->parameters();require(!params.empty(),"VST3 UI params missing");plugin->setParameter(params[0].id,.8);
            }
        }
        if(frame==289 && app.document_.channels[0].kind=="vst3") {
            require(app.pluginStateUnsaved_ && app.hasUnsavedChanges(),"VST3 dirty notification did not reach UI");
            app.saveTo(app.user_/"vst3-dirty-ui.cwv");require(!app.hasUnsavedChanges(),"VST3 save left dirty indicator");
            auto restored=makeVst3(pathFromUtf8(app.document_.channels[0].asset),48000,0);restorePluginState(*restored,app.document_.channels[0].pluginState);
            require(restored->parameters()[0].value>.5,"VST3 GUI saved old parameter");app.stop();
            std::cout<<"UI VST3 dirty PASS: engine notification, unsaved indicator, save and restore\n";
        }
    }
    void midiRecordingInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        std::uint64_t eventTimestamp=0;
        auto send = [&](unsigned status, unsigned key, unsigned value) {
            app.handleMidi(status | (key << 8) | (value << 16),eventTimestamp);
        };
        auto advance = [&](unsigned frames) {
            std::vector<float> block(frames * 2);
            app.engine_.process(block.data(), frames);
        };
        if (frame == 1) {
            app.document_.referenceHz = 431;
            original = app.document_;
            app.seekBeat_ = 3;
            click(app.midiButtonBox_);
        }
        if (frame == 2 || frame == 5 || frame == 10 || frame == 14)
            io.AddMouseButtonEvent(0, false);
        if (frame == 4) {
            require(app.midiPopupOpen_, "MIDI popup absent");
            click(app.midiRecordBox_);
        }
        if (frame == 6) {
            require(bool(app.midiTake_) && app.playing_, "MIDI recording button failed");
            require(std::abs(app.midiTake_->origin() - 3) < 1e-6, "MIDI take origin moved");
            advance(12000);
            eventTimestamp=app.engine_.midiEventFirstTimestamp();
            require(eventTimestamp!=0,"MIDI audio clock absent");
            send(208,32,0);send(176,74,25);
            send(224,0,0); // Bend precedes Note On and must be recorded at its start.
            send(144, 69, 96);
            eventTimestamp=0; // GUI consumes Note On half a beat late; driver stamp preserves origin.
            send(224,0,64);
            send(208,64,0);send(176,74,50);
            send(145, 69, 127);
            send(176, 64, 127);
            send(128, 69, 0);
            advance(12000);
            require(app.document_ == original, "Staged MIDI notes mutated document");
        }
        if (frame == 7) {
            send(176, 64, 0);
            advance(12000);
        }
        if (frame == 9)
            click(app.midiKeepBox_);
        if (frame == 11) {
            require(!app.midiTake_ && !app.playing_, "Keep did not stop recording");
            require(app.document_.patterns.size() == original.patterns.size() + 1 &&
                        app.document_.clips.size() == original.clips.size() + 1,
                    "Take not committed as new part");
            require(app.document_.patterns[0] == original.patterns[0], "Accompaniment altered");
            const auto &notes = app.document_.patterns.back().notes;
            require(notes.size() == 2 && notes[0].pitch.value == 431 && notes[1].pitch.value == 431,
                    "Recorded pitch lost");
            require(notes[0].pitchCurve.size()==2 && notes[0].pitchCurve[0].at==Beat{} && notes[0].pitchCurve[0].cents==-200 && notes[0].pitchCurve[1].at==Beat(1,2) && notes[0].pitchCurve[1].cents==0,"GUI MIDI bend curve timing lost");
            require(notes[1].pitchCurve.empty(),"Recorded bend crossed member channel");
            require(notes[0].pressureCurve.size()==2 && notes[0].pressureCurve[0].at==Beat{} && notes[0].pressureCurve[1].at==Beat(1,2),"GUI pressure curve timing lost");
            require(notes[0].brightnessCurve.size()==2 && notes[0].brightnessCurve[0].value==25./127 && notes[0].brightnessCurve[1].value==50./127,"GUI brightness curve values lost");
            require(notes[1].pressureCurve.empty() && notes[1].brightnessCurve.empty(),"Recorded expression crossed channel");
            require(std::abs(notes[0].duration.value() - 1) < 1e-6, "Pedal duration incorrect");
            require(std::abs(notes[1].duration.value() - 1) < 1e-6, "Held key not closed");
            require(std::abs(notes[0].velocity - 96. / 127) < 1e-12, "Velocity lost");
            auto saved = app.document_;
            app.restoreHistory(false);
            require(app.document_ == original, "Take not a single undo");
            app.restoreHistory(true);
            require(app.document_ == saved, "Take redo lost data");
            auto path = app.user_ / "midi-take.cwv";
            saveProject(saved, path);
            require(loadProject(path) == saved, "Take save roundtrip failed");
            auto takeOnly = saved;
            for (auto &clip : takeOnly.clips)
                clip.muted = clip.id != saved.clips.back().id;
            auto replayOwner = std::make_unique<AudioEngine>(); auto &replay = *replayOwner;
            replay.prepare(takeOnly, app.base_, 48000);
            replay.seek(72000);
            std::vector<float> samples(24000);
            replay.process(samples.data(), 12000);
            require(std::any_of(samples.begin(), samples.end(),
                                [](float x) { return std::abs(x) > .001f; }),
                    "Recorded take replay silent");
            original = saved;
            app.startMidiRecording();
            send(144, 60, 100);
            advance(12000);
        }
        if (frame == 13)
            click(app.midiDiscardBox_);
        if (frame == 15) {
            require(!app.midiTake_ && app.document_ == original, "Discard changed project");
            app.startMidiRecording();
            app.finishMidiRecording(true);
            require(app.document_ == original, "Empty take changed project");
            app.loop_ = true;
            bool rejected = false;
            try {
                app.startMidiRecording();
            } catch (const std::exception &) {
                rejected = true;
            }
            require(rejected && !app.midiTake_, "Loop recording incorrectly accepted");
            app.loop_ = false;
            app.startMidiRecording();
            send(144, 60, 100);
            advance(12000);
            app.pause();
            require(!app.midiTake_ && !app.playing_ &&
                        app.document_.patterns.size() == original.patterns.size() + 1,
                    "Pause lost take");
        }
        if (frame == 16) {
            original = app.document_;
            app.startMidiRecording();
            send(144, 60, 100);
            advance(12000);
        }
        if (frame == 17)
            io.AddKeyEvent(ImGuiKey_Space, true);
        if (frame == 18) {
            io.AddKeyEvent(ImGuiKey_Space, false);
            require(!app.midiTake_ && !app.playing_ &&
                        app.document_.patterns.size() == original.patterns.size() + 1,
                    "Space lost take");
        }
        if (frame == 19)
            click(app.midiButtonBox_);
        if (frame == 20)
            io.AddMouseButtonEvent(0, false);
        if (frame == 21) {
            require(app.midiPopupOpen_, "Recording modal blocked UI after Space");
            std::cout << "UI MIDI RECORDING PASS: start/keep/discard buttons, accompaniment, "
                         "cursor, pedal, overlapping notes, velocity, held stop, undo/redo, save, "
                         "empty, loop guard, pause, Space and modal cleanup\n";
        }
        if (frame == 22) {
            original = app.document_;
            app.midiCountInBars_ = 1;
            click(app.midiRecordBox_);
        }
        if (frame == 23 || frame == 27)
            io.AddMouseButtonEvent(0, false);
        if (frame == 24) {
            require(bool(app.midiTake_) && app.engine_.countInRemaining() == 96000,
                    "Count-in not started");
            const auto start = app.engine_.position();
            send(144, 69, 100);
            advance(48000);
            require(app.midiTake_->size() == 0 && app.engine_.position() == start,
                    "Pre-roll recorded keys or advanced cursor");
        }
        if (frame == 25) {
            advance(60000);
            require(!app.engine_.countInRemaining(), "Countdown did not end");
            send(144, 69, 100);
            advance(12000);
            send(128, 69, 0);
        }
        if (frame == 26)
            click(app.midiKeepBox_);
        if (frame == 28) {
            require(!app.midiTake_ && app.document_.patterns.size() == original.patterns.size() + 1,
                    "Count-in take missing");
            const auto &notes = app.document_.patterns.back().notes;
            require(notes.size() == 1 && std::abs(notes[0].start.value() - .5) < 1e-6 &&
                        std::abs(notes[0].duration.value() - .5) < 1e-6,
                    "Pre-roll changed recorded music times");
            app.restoreHistory(false);
            require(app.document_ == original, "Count-in take undo failed");
            std::cout << "UI COUNT-IN PASS: countdown audio, frozen cursor, ignored keys, note "
                         "timing and undo\n";
        }
        if (frame == 29)
            click(app.metronomeBox_);
        if (frame == 30)
            io.AddMouseButtonEvent(0, false);
        if (frame == 31)
            require(app.metronome_, "Transport metronome checkbox failed");
        if(frame==32){app.metronome_=false;app.document_.loopRange=true;app.document_.loopStart=Beat(1);app.document_.loopEnd=Beat(2);app.loop_=true;app.seekBeat_=0;app.midiCountInBars_=0;for(auto &clip:app.document_.clips)clip.muted=true;app.document_.channels[0].kind="sf2";app.document_.channels[0].asset=pathToUtf8(std::filesystem::path(__FILE__).parent_path()/"fixtures/calibrated-sine.sf2");app.preparedDocument_.reset();original=app.document_;click(app.midiButtonBox_);}
        if(frame==33 || frame==36 || frame==43 || frame==49)io.AddMouseButtonEvent(0,false);
        if(frame==35)click(app.midiRecordBox_);
        if(frame==37){
            require(app.midiTake_ && app.midiLoop_ && app.midiTake_->origin()==1,"Loop recording did not seek inside explicit range");advance(36000);const auto ns=app.engine_.midiEventFirstTimestamp();eventTimestamp=ns+250000000;send(144,69,96);eventTimestamp=ns+375000000;send(224,0,0);send(208,64,0);send(176,74,50);eventTimestamp=ns+625000000;send(128,69,0);
            require(app.document_==original && app.midiTake_->size()==1,"Loop staging changed accompaniment");
        }
        if(frame==38){settlePlaybackCompilation(app);advance(12000);}
        if(frame==39){advance(16000);require(app.playing_ && app.midiTake_ && app.engine_.peak()>.001,"Completed loop pass was not replayed live");require(app.document_==original,"Loop playback prematurely committed project");}
        if(frame==40){send(145,69,127);send(177,64,127);send(129,69,0);send(225,127,127);advance(64000);require(app.midiPerformance_.voices()==1 && app.engine_.instrument(0)->logicalVoices()>=1,"Loop wrap lost a sustained live key");}
        if(frame==41){send(209,80,0);send(177,74,100);send(177,64,0);}
        if(frame==42)click(app.midiKeepBox_);
        if(frame==45){
            require(!app.midiTake_ && !app.midiLoop_ && !app.playing_ && app.document_.patterns.size()==original.patterns.size()+1,("Loop take did not commit once; status="+app.status_+"; error="+app.midiError_).c_str());const auto &clip=app.document_.clips.back();const auto &notes=app.document_.patterns.back().notes;require(clip.start==Beat(1) && clip.length==Beat(1) && notes.size()>=5,"Loop part span or cross-loop segments lost");
            for(const auto &note:notes)require(note.pitch.value==431 && note.start.value()>=0 && note.start.value()+note.duration.value()<=1.000001,"Loop fold changed Hz or escaped range");require(!notes[1].pitchCurve.empty() && notes[1].pitchCurve.front().cents==-200 && !notes[1].pressureCurve.empty(),"Loop continuation lost expressions");
            const auto saved=app.document_;app.restoreHistory(false);require(app.document_==original,"Loop take is not one undo");app.restoreHistory(true);require(app.document_==saved,"Loop redo changed data");app.saveTo(app.user_/"midi-loop-take.cwv");require(loadProject(app.user_/"midi-loop-take.cwv")==saved,"Loop project roundtrip failed");original=saved;
            std::cout<<"UI MIDI LOOP KEEP PASS: stamped cross-boundary notes, live overdub replay, sustained member key, expressions, Hz, one-part commit, undo/redo and save\n";
            app.startMidiRecording();send(144,60,100);advance(24000);
        }
        if(frame==46)advance(40000);
        if(frame==48)click(app.midiDiscardBox_);
        if(frame==51){require(!app.midiTake_ && !app.midiLoop_ && app.document_==original && !app.preparedDocument_,"Discard left an overdub plan cached as the document");app.play();auto reference=std::make_unique<AudioEngine>();reference->prepare(original,app.base_,48000);reference->setLoop(true);reference->seek(24000);std::vector<float> actual(24000),expected(24000);app.engine_.process(actual.data(),12000);reference->process(expected.data(),12000);for(unsigned i=0;i<actual.size();++i)require(std::abs(actual[i]-expected[i])<1e-6,"Discarded MIDI pass leaked into replay");app.stop();std::cout<<"UI MIDI LOOP DISCARD PASS: staged plan discarded and baseline replay restored\n";}
        if(frame==52){app.seekBeat_=1.5;app.play();advance(60000);const auto at=app.engine_.capturePosition();const auto ns=app.engine_.midiEventFirstTimestamp(true);require(at==96000 && app.engine_.midiEventFrameAt(ns+1000000000,true)==84000,"Running-loop capture clock was not available before Record");app.startMidiRecording();require(app.midiTake_->origin()==4,"Joining a running loop lost elapsed passes");send(144,69,100);advance(12000);send(128,69,0);app.finishMidiRecording(true);require(app.document_.patterns.back().notes.size()==1 && app.document_.patterns.back().notes[0].start==Beat(0) && app.document_.patterns.back().notes[0].duration==Beat(1,2),"Joining running loop shifted recorded note");std::cout<<"UI MIDI LOOP JOIN PASS: pre-existing unfolded clock and mid-play recording after multiple wraps\n";}
        if(frame==53){app.document_.loopEnd=Beat(481,480);original=app.document_;app.seekBeat_=1;app.startMidiRecording();send(144,69,100);advance(26000);}
        if(frame==54){require(!app.midiTake_ && !app.midiLoop_ && !app.playing_ && app.document_.patterns.size()==original.patterns.size()+1 && app.document_.patterns.back().notes.size()==512,"Short-loop pass limit did not close and preserve 512 bounded segments");std::cout<<"UI MIDI LOOP LIMIT PASS: 512-pass automatic stop retains bounded held-note segments\n";}
        if(frame==55){app.document_.loopEnd=Beat(2);app.loop_=false;app.seekBeat_=0;app.play();advance(12000);app.pause();require(app.paused_ && app.seekBeat_==.5,"Paused-outside-loop fixture wrong");app.loop_=true;app.startMidiRecording();require(app.midiLoop_ && app.midiTake_->origin()==1 && !app.paused_,"Paused transport resumed outside the MIDI loop");app.finishMidiRecording(false);std::cout<<"UI MIDI LOOP PAUSED START PASS: outside-range paused transport restarts at loop In\n";}
        if(frame==56){for(auto &clip:app.document_.clips)clip.muted=true;app.document_.channels[0].kind="clap";app.document_.channels[0].asset=pathToUtf8(app.base_/"CentweaveTestSynth.clap");app.document_.channels[0].pluginState.clear();app.seekBeat_=1;app.startMidiRecording();app.engine_.instrument(0)->setParameter(0,.8);send(144,69,100);advance(24000);}
        if(frame==57){advance(24000);app.finishMidiRecording(false);require(!app.document_.channels[0].pluginState.empty(),"Discard did not capture current plugin state");app.play();require(std::abs(app.engine_.instrument(0)->parameters()[0].value-.8)<1e-5,"Discard reset edited plugin parameters");app.stop();app.startMidiRecording();app.engine_.instrument(0)->setParameter(0,.6);send(144,69,100);advance(12000);send(128,69,0);app.finishMidiRecording(true);app.play();require(std::abs(app.engine_.instrument(0)->parameters()[0].value-.6)<1e-5,"Keep reset edited plugin parameters");app.stop();app.saveTo(app.user_/"midi-loop-plugin-state.cwv");auto loaded=loadProject(app.user_/"midi-loop-plugin-state.cwv");auto restored=makePlugin(pathFromUtf8(loaded.channels[0].asset),48000,0,loaded.channels[0].pluginState);require(std::abs(restored->parameters()[0].value-.6)<1e-5,"Loop plugin parameter did not survive save/reopen");std::cout<<"UI MIDI LOOP PLUGIN STATE PASS: discard/keep preserve edited parameters across rebuild and save/reopen\n";}




        if(frame==58){
            app.stop();app.document_=Document{};app.document_.channels[0].kind="raster";app.document_.patterns[0].notes.clear();app.history_=History{};app.preparedDocument_.reset();app.loop_=false;app.seekBeat_=0;app.playlistVisible_=true;app.play();
            auto before=app.document_;for(unsigned i=0;i<5000;++i)app.document_.patterns[0].notes.push_back({"background-ui-"+std::to_string(i),Beat::fromDouble(6+i/10000.),Beat(1,8),Pitch{PitchBinding::AbsoluteHz,431},.5});app.changed(before);
            require(app.playing_ && app.playbackCompileTicket_,"GUI future edit did not submit asynchronous work");
            before=app.document_;app.document_.patterns[0].notes.back().pitch.value=442;app.changed(before);before=app.document_;app.document_.patterns[0].notes.back().pitch.value=443;app.changed(before);
        }
        if(frame==60){settlePlaybackCompilation(app);require(app.playing_ && app.preparedDocument_ && *app.preparedDocument_==app.document_ && app.document_.patterns[0].notes.back().pitch.value==443,"Latest GUI edit was not published");advance(256);std::cout<<"UI BACKGROUND LATEST PASS: asynchronous edit submission, rapid edits coalesced, latest snapshot queued\n";}
        if(frame==61){auto before=app.document_;app.document_.patterns[0].notes.back().pitch.value=444;app.changed(before);require(app.playbackCompileTicket_,"Stop-cancel fixture missing work");const auto generation=app.engine_.playbackGeneration();app.stop();require(!app.playbackCompileTicket_ && !app.playbackReady_ && app.engine_.playbackGeneration()!=generation,"Stop failed to cancel pending publication");app.play();app.pollPlaybackCompilation();require(app.playing_ && *app.preparedDocument_==app.document_,"Late result replaced restarted playback");}
        if(frame==63){auto before=app.document_;app.document_.patterns[0].notes.back().pitch.value=445;app.changed(before);const auto generation=app.engine_.playbackGeneration();app.setPlaybackCursor(.5);app.pollPlaybackCompilation();require(!app.playbackCompileTicket_ && app.playing_ && app.engine_.position()==12000 && generation!=app.engine_.playbackGeneration(),"Seek accepted old compilation or lost location");std::cout<<"UI BACKGROUND CANCEL PASS: Stop and seek retire old compiler generations while keeping edits\n";}
        if(frame==65){auto before=app.document_;app.document_.patterns[0].notes[0].start=Beat(0);app.changed(before);require(app.playing_ && app.playbackCompileTicket_,"Late edit was not staged");settlePlaybackCompilation(app);const auto position=app.engine_.position();advance(256);require(app.playing_ && app.preparedDocument_ && app.engine_.position()==position+256 && !app.engine_.takePlanRejection() && app.document_.patterns[0].notes[0].start==Beat(0),"Past edit interrupted continuous transport");app.saveTo(app.user_/"background-playback.cwv");require(loadProject(app.user_/"background-playback.cwv")==app.document_,"Background edit persistence failed");std::cout<<"UI BACKGROUND LATE PASS: past edit reconciled without stopping; edited project saved\n";}
        if(frame==66){
            app.stop();app.document_=Document{};app.document_.patterns[0].notes={{"gui-live-held",Beat(0),Beat(4),Pitch{PitchBinding::AbsoluteHz,440},.75}};app.history_=History{};app.preparedDocument_.reset();app.loop_=false;app.seekBeat_=0;app.play();advance(12000);
            auto before=app.document_;app.document_.patterns[0].notes[0].pitch.value=431;app.changed(before);settlePlaybackCompilation(app);advance(256);require(app.playing_ && app.engine_.position()==12256 && app.engine_.instrument(0)->logicalVoices()==1 && app.engine_.peak()>0,"GUI held pitch lost transport or sound");
            before=app.document_;app.document_.patterns[0].notes[0].duration=Beat(8);app.changed(before);settlePlaybackCompilation(app);advance(256);require(app.playing_ && app.engine_.position()==12512 && app.engine_.instrument(0)->logicalVoices()==1,"GUI held duration stopped playback");
        }
        if(frame==67){auto before=app.document_;app.document_.patterns[0].notes.clear();app.changed(before);settlePlaybackCompilation(app);advance(256);require(app.playing_ && app.engine_.position()==12768 && !app.engine_.instrument(0)->logicalVoices(),"GUI held deletion stopped playback or left voice");app.restoreHistory(false);settlePlaybackCompilation(app);advance(256);require(app.playing_ && app.engine_.instrument(0)->logicalVoices()==1,"GUI held Undo did not restore voice");app.saveTo(app.user_/"live-note-edit.cwv");require(loadProject(app.user_/"live-note-edit.cwv")==app.document_,"GUI live edit save mismatch");std::cout<<"UI LIVE NOTES PASS: held pitch/duration/delete/Undo preserve transport, audible restoration and save\n";}

        if(frame==69){
            const auto target=app.user_/"live-source-copy.sf2";std::filesystem::copy_file(app.sf2Path(),target,std::filesystem::copy_options::overwrite_existing);const auto notes=app.document_.patterns;const auto position=app.engine_.position();const auto owner=app.engine_.instrument(0);app.useAsset(target,0);require(app.playing_ && app.playbackCompileTicket_ && app.document_.patterns==notes,"Browser source replacement stopped or changed notes");settlePlaybackCompilation(app);advance(37);app.engine_.mainThreadTick();require(app.playing_ && app.engine_.position()==position+37 && app.engine_.instrument(0)==owner && app.engine_.playbackUpdatePending(),"GUI source ownership changed during fade");advance(219);app.engine_.mainThreadTick();require(app.playing_ && app.engine_.instrument(0)!=owner && app.engine_.instrument(0)->logicalVoices()==1 && !app.engine_.playbackUpdatePending(),"GUI source swap did not finish");
        }
        if(frame==70){app.restoreHistory(false);settlePlaybackCompilation(app);advance(256);app.engine_.mainThreadTick();require(app.playing_ && app.engine_.instrument(0)->logicalVoices()==1 && !app.engine_.playbackUpdatePending(),"Source Undo stopped or lost held note");app.saveTo(app.user_/"source-swap.cwv");require(loadProject(app.user_/"source-swap.cwv")==app.document_,"Source swap project save mismatch");std::cout<<"UI SOURCE SWAP PASS: Browser replace, continuous Transport, delayed GUI ownership, Undo, save\n";}
        if(frame==72){const auto owner=app.engine_.instrument(0);const auto position=app.engine_.position();auto before=app.document_;app.document_.channels[0].asset=pathToUtf8(app.user_/"missing-source-swap.sf2");app.changed(before);settlePlaybackCompilation(app);advance(256);require(app.playing_ && app.engine_.position()==position+256 && app.engine_.instrument(0)==owner && !app.playbackCompileError_.empty(),"Source load error interrupted original audio");require(app.status_=="Source update failed. Original sound continues; edits retained.","Source load error missing truthful status");app.restoreHistory(false);settlePlaybackCompilation(app);advance(256);app.engine_.mainThreadTick();require(app.playing_ && app.playbackCompileError_.empty(),"Undo failed to recover a rejected source target");std::cout<<"UI SOURCE ERROR PASS: missing source keeps original playback, error shown, Undo recovers\n";}
        if(frame==74){app.useAsset(app.user_/"live-source-copy.sf2",0);settlePlaybackCompilation(app);require(app.playing_ && app.engine_.hasUnappliedPlaybackUpdate(),"Queued source stop fixture absent");app.stop();require(!app.playing_ && !app.preparedDocument_,"Stop retained an unapplied target cache");app.play();require(app.playing_ && *app.preparedDocument_==app.document_ && app.engine_.playbackCompileContext().overrideAsset==app.document_.channels[0].asset,"Restart reused old source after dropping queued update");advance(256);}
        if(frame==75){app.restoreHistory(false);settlePlaybackCompilation(app);const auto position=app.engine_.position();app.pause();require(app.paused_ && app.engine_.hasUnappliedPlaybackUpdate(),"Pause discarded queued source");app.play();advance(256);app.engine_.mainThreadTick();require(app.playing_ && app.engine_.position()==position+256 && !app.engine_.playbackUpdatePending(),"Pause/resume failed to adopt queued source");}
        if(frame==77){app.useAsset(app.user_/"live-source-copy.sf2",0);require(app.playing_ && app.playbackCompileTicket_,"Source stop-cancel fixture absent");app.stop();app.pollPlaybackCompilation();require(!app.playbackCompileTicket_ && !app.playing_,"Source work survived stop");app.play();require(app.playing_ && *app.preparedDocument_==app.document_,"Restart did not load the selected source");advance(256);std::cout<<"UI SOURCE CANCEL PASS: pre-publication cancellation, queued Stop rebuild and Pause/resume preserve current source\n";}
        if(frame==79){
            app.stop();app.document_=Document{};Channel plugin;plugin.id="source-swap-plugin";plugin.kind="clap";plugin.asset=pathToUtf8(app.base_/"CentweaveTestSynth.clap");app.document_.channels.push_back(plugin);app.document_.patterns[0].notes={{"source-param-held",Beat(0),Beat(4),Pitch{PitchBinding::AbsoluteHz,431},.7}};app.history_=History{};app.preparedDocument_.reset();app.seekBeat_=0;app.play();app.engine_.instrument(1)->setParameter(0,.81);advance(256);
            app.useAsset(app.user_/"live-source-copy.sf2",0);settlePlaybackCompilation(app);require(app.engine_.hasUnappliedPlaybackUpdate(),"Plugin retention fixture did not queue");app.stop();require(!app.preparedDocument_ && !app.document_.channels[1].pluginState.empty(),"Pending Stop did not capture untouched plugin");app.play();advance(256);const auto parameters=app.engine_.instrument(1)->parameters();const auto gain=std::find_if(parameters.begin(),parameters.end(),[](const auto &p){return p.id==0;});require(gain!=parameters.end() && std::abs(gain->value-.81)<1e-6,"Source cancellation reverted untouched plugin parameter");std::cout<<"UI SOURCE PLUGIN STATE PASS: dropping an unapplied source preserves the untouched plugin on restart\n";
        }

        if(frame==80){
            app.engine_.instrument(1)->setParameter(0,.63);advance(256);app.useAsset(app.base_/Document{}.channels[0].asset,0);require(app.playbackCompileTicket_,"Pre-publication source fixture absent");app.stop();app.play();advance(256);const auto parameters=app.engine_.instrument(1)->parameters();const auto gain=std::find_if(parameters.begin(),parameters.end(),[](const auto &p){return p.id==0;});require(app.playing_ && gain!=parameters.end() && std::abs(gain->value-.63)<1e-6,"Pre-publication source cancellation reverted untouched plugin");std::cout<<"UI SOURCE PREPUBLICATION STATE PASS: canceled background loading retains unrelated native parameters\n";
        }



        if(frame==82){
            app.stop();app.document_=Document{};app.history_=History{};app.channelIndex_=0;app.seekBeat_=0;app.loop_=false;app.preparedDocument_.reset();
            const auto path=app.base_/"CentweaveTestSynth.clap";auto seed=makePlugin(path,48000,0,{});seed->setParameter(0,.2);
            auto &channel=app.document_.channels[0];channel.kind="clap";channel.asset=pathToUtf8(path);channel.pluginState=capturePluginState(*seed);
            app.document_.patterns[0].notes={{"native-ui-held",Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,431},.7,channel.id}};app.document_.clips[0].length=Beat(8);
            app.play();advance(256);app.engine_.instrument(0)->setParameter(0,.81);advance(64);const auto old=app.engine_.instrument(0);const auto position=app.engine_.position();app.replacePluginFromPath(path);
            require(app.playing_ && app.playbackCompileTicket_,"Native replacement stopped instead of staging");const auto requested=app.document_.channels[0].pluginState;app.saveTo(app.user_/"native-source-pending.cwv");require(loadProject(app.user_/"native-source-pending.cwv").channels[0].pluginState==requested && app.document_.channels[0].pluginState==requested,"Save overwrote incoming source state");settlePlaybackCompilation(app);advance(64);app.engine_.mainThreadTick();require(app.engine_.instrument(0)==old,"Native source retired before warmup/fade");advance(256);app.engine_.mainThreadTick();app.preserveRetiredSourceStates();require(app.playing_ && app.engine_.instrument(0)!=old && app.engine_.position()==position+320 && !app.engine_.playbackUpdatePending(),"Native replacement did not hand off without stopping");
        }
        if(frame==83){
            app.engine_.instrument(0)->setParameter(0,.67);advance(32);app.restoreHistory(false);settlePlaybackCompilation(app);advance(512);app.engine_.mainThreadTick();app.preserveRetiredSourceStates();require(app.playing_ && std::abs(app.engine_.instrument(0)->parameters()[0].value-.81)<1e-6,"Native Undo lost outgoing live parameter");
        }
        if(frame==84){
            app.restoreHistory(true);settlePlaybackCompilation(app);advance(512);app.engine_.mainThreadTick();app.preserveRetiredSourceStates();require(app.playing_ && std::abs(app.engine_.instrument(0)->parameters()[0].value-.67)<1e-6,"Native Redo lost outgoing live parameter");
            app.saveTo(app.user_/"native-source-live.cwv");require(loadProject(app.user_/"native-source-live.cwv")==app.document_,"Native transition save differs");require(app.preparedDocument_->channels[0].pluginState==app.document_.channels[0].pluginState,"Saved parameters left a stale playback source baseline");
        }
        if(frame==85){
            const auto notes=app.document_.patterns;app.useAsset(app.base_/Document{}.channels[0].asset,0);settlePlaybackCompilation(app);advance(512);app.engine_.mainThreadTick();app.preserveRetiredSourceStates();require(app.playing_ && app.document_.patterns==notes && app.document_.channels[0].pluginState.empty() && app.document_.channels[0].pluginOutputRoutes.empty() && app.engine_.instrument(0)->logicalVoices()==1,"Native-to-SF2 source lost notes or retained plugin fields");
        }
        if(frame==86){
            app.restoreHistory(false);settlePlaybackCompilation(app);advance(512);app.engine_.mainThreadTick();app.preserveRetiredSourceStates();require(app.playing_ && app.document_.channels[0].kind=="clap" && std::abs(app.engine_.instrument(0)->parameters()[0].value-.67)<1e-6,"SF2-to-native Undo failed");
            const auto owner=app.engine_.instrument(0);auto before=app.document_;app.document_.channels[0].asset=pathToUtf8(app.user_/"missing-native.clap");app.changed(before);settlePlaybackCompilation(app);advance(64);require(app.playing_ && app.engine_.instrument(0)==owner && !app.playbackCompileError_.empty(),"Native preparation error interrupted old sound");app.restoreHistory(false);settlePlaybackCompilation(app);advance(512);app.engine_.mainThreadTick();
        }
        if(frame==88){
            app.replacePluginFromPath(app.base_/"CentweaveTestSynth.clap");require(app.playbackCompileTicket_,"Native cancel fixture absent");app.stop();app.play();advance(512);require(app.playing_ && !app.engine_.takePluginProcessingError(),"Canceled native preparation contaminated restart");app.stop();std::cout<<"UI NATIVE SOURCE PASS: deferred replace, warm/fade, continuous transport, Undo/Redo live states, save, SF2/native switch, missing plugin and cancellation\n";
        }
    }
    void midiInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto send = [&](unsigned status, unsigned key, unsigned value) {
            app.handleMidi(status | (key << 8) | (value << 16));
        };
        if (frame == 1) {
            original = app.document_;
            auto channel = app.document_.channels[0];
            channel.id = newId();
            channel.name = "MIDI Piano";
            app.document_.channels.push_back(channel);
            app.document_.tuning = justScale();
            importKeyboardMapping(app.document_, "2\n0\n127\n69\n69\n431\n12\n0\nx\n");
            send(144, 70, 100); // KBM silent gap
            std::array<float, 512> silence{};
            app.auditionEngine_.process(silence.data(), 256);
            require(std::all_of(silence.begin(), silence.end(), [](float x) { return x == 0; }),
                    "Silent MIDI KBM key sounded");
            send(128, 70, 0);
            send(144, 69, 96);
            std::vector<float> sound(12000);
            app.auditionEngine_.process(sound.data(), 6000);
            require(std::any_of(sound.begin(), sound.end(),
                                [](float x) { return std::abs(x) > .001f; }),
                    "MIDI had no audio");
            send(176, 64, 127);
            send(128, 69, 0);
            require(app.midiPerformance_.voices() == 1, "MIDI sustain released voice early");
            send(176, 64, 0);
            require(app.midiPerformance_.voices() == 0, "MIDI pedal up failed");
        }
        if (frame == 2) {
            send(144, 69, 80);
            app.channelIndex_ = 1;
            app.midiTick();
            require(app.midiPerformance_.voices() == 0, "Track switch retained MIDI voices");
            send(144, 69, 110);
            require(!app.midiMain_ && app.auditionChannel_ == app.document_.channels[1].id,
                    "MIDI wrong target track");
            app.play();
            send(144, 69, 110);
            require(app.midiMain_ && app.midiChannel_ == 1, "Playing MIDI wrong channel");
            std::array<float, 512> block{};
            app.engine_.process(block.data(), 256);
            app.pause();
            require(app.midiPerformance_.voices() == 0, "Pause retained MIDI held state");
            send(144, 69, 110);
            require(app.paused_ && !app.midiMain_, "MIDI audition destroyed paused position");
            app.stop();
            require(app.document_.patterns == original.patterns,
                    "MIDI audition recorded or modified notes");
        }
        if (frame == 3) {
            auto box = app.midiButtonBox_;
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 4 || frame == 8)
            io.AddMouseButtonEvent(0, false);
        if (frame == 5)
            require(app.midiPopupOpen_, "MIDI popup did not open");
        if (frame == 6)
            send(144, 69, 90);
        if (frame == 7) {
            auto box = app.midiPanicBox_;
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 9) {
            require(app.midiPerformance_.voices() == 0, "MIDI Panic button failed");
            std::cout << "UI MIDI PASS: KBM gaps, audio, pedal, target track, transport, panic, "
                         "unchanged notes\n";
        }
    }
    void kbmInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        if (frame == 1) {
            original = app.document_;
            const auto scale = app.user_ / "test.scl", mapping = app.user_ / "test.kbm";
            {
                std::ofstream file(scale);
                file << "Test ratio scale\n3\n3/2\n2/1\n3/1\n";
            }
            {
                std::ofstream file(mapping);
                file << "2\n48\n84\n60\n60\n431.0\n3\n0\nx\n";
            }
            app.dropFile(pathToUtf8(scale).c_str());
            app.dropFile(pathToUtf8(mapping).c_str());
            require(app.document_.tuning.keyboardMapping.has_value(), "Dropped KBM not imported");
            require(app.document_.patterns == original.patterns, "KBM import modified notes");
            app.auditionKey(61);
            require(!app.keyboardId_, "Unmapped key produced a voice");
            app.auditionKey(60);
            require(app.keyboardId_ != 0, "Mapped key did not audition");
            std::vector<float> samples(12000);
            app.auditionEngine_.process(samples.data(), 6000);
            require(std::any_of(samples.begin(), samples.end(),
                                [](float v) { return std::abs(v) > .001f; }),
                    "Mapped audition had no audio");
            app.keyboardOff();
        }
        if (frame == 2)
            click(app.tuningButtonBox_);
        if (frame == 3 || frame == 10)
            io.AddMouseButtonEvent(0, false);
        if(frame==4){const auto box=app.mappingCopyBox_;io.AddMousePosEvent((box[0]+box[2])/2,(box[1]+box[3])/2);}
        if (frame == 6) click(app.mappingCopyBox_);
        if (frame == 7) io.AddMouseButtonEvent(0,false);
        if (frame == 8) {
            require(app.tuningOpen_, "Tuning popup did not open");
            require(app.status_==app.L("Scala mapping copied."),"Mapping copy button did not activate before clipboard validation");
            auto mapping=parseKeyboardMapping(ImGui::GetClipboardText());
            require(mapping==*app.document_.tuning.keyboardMapping,"Copied mapping changed precision or gaps");
            auto path=app.user_/("mapping-export-"+newId()+".kbm");app.exportTuningFile(path);
            std::ifstream file(path);std::string text((std::istreambuf_iterator<char>(file)),{});
            require(parseKeyboardMapping(text)==mapping,"Written mapping differs from clipboard");
            require(app.document_.patterns==original.patterns,"Mapping export changed notes");
            std::cout<<"UI KBM export PASS: actual copy, file roundtrip, gaps and unchanged notes\n";
        }
        if (frame == 9)
            click(app.mappingClearBox_);
        if (frame == 11) {
            require(!app.document_.tuning.keyboardMapping, "Remove mapping button failed");
            require(app.document_.patterns == original.patterns, "Mapping removal changed notes");
            app.restoreHistory(false);
            require(app.document_.tuning.keyboardMapping.has_value(), "Mapping remove undo failed");
            app.restoreHistory(true);
            require(!app.document_.tuning.keyboardMapping, "Mapping remove redo failed");
            std::cout << "UI KBM PASS: SCL/KBM drop, mapped audition, silent gap, remove, "
                         "undo/redo, unchanged notes\n";
        }
        if(frame == 12) click(app.historicalMenuBox_);
        if(frame == 13 || frame == 16) io.AddMouseButtonEvent(0,false);
        if(frame == 15) { require(app.werckPresetBox_[2]>app.werckPresetBox_[0],"Historical submenu did not render");click(app.werckPresetBox_); }
        if(frame == 18) {
            require(app.document_.tuning.name=="Werckmeister III","Historical preset selection failed");
            require(app.document_.patterns==original.patterns,"Preset selection changed notes");
            require(!app.document_.tuning.keyboardMapping,"Preset retained incompatible KBM");
            app.restoreHistory(false);require(app.document_.tuning.name=="Test ratio scale","Preset undo failed");
            app.restoreHistory(true);require(app.document_.tuning.name=="Werckmeister III","Preset redo failed");
            auto path=app.user_/"historical-preset.cwv";saveProject(app.document_,path);
            require(loadProject(path)==app.document_,"GUI preset roundtrip failed");
            click(app.tuningButtonBox_);
            std::cout<<"UI historical tuning PASS: actual submenu/preset click, unchanged notes, undo/redo and save\n";
        }
        if(frame == 19) io.AddMouseButtonEvent(0,false);
        if(frame == 22) click(app.scaleCopyBox_);
        if(frame == 23) io.AddMouseButtonEvent(0,false);
        if(frame == 25) {
            auto copied=parseScala(ImGui::GetClipboardText());
            require(copied.intervals==app.document_.tuning.intervals,"Copied Scala lost intervals");
            auto path=app.user_/("exported-scale-"+newId()+".scl");app.exportTuningFile(path);
            std::ifstream file(path);std::string text((std::istreambuf_iterator<char>(file)),{});
            require(parseScala(text).intervals==copied.intervals,"Written Scala differs from clipboard");
            bool rejected=false;try{app.exportTuningFile(path);}catch(const std::runtime_error &){rejected=true;}
            require(rejected && app.document_.patterns==original.patterns,"Export overwrote file or changed notes");
            std::cout<<"UI Scala export PASS: actual copy, file roundtrip and overwrite refusal\n";
        }
        if(frame==26) click(app.scaleRootButtonBox_);
        if(frame==27 || frame==31 || frame==36 || frame==39) io.AddMouseButtonEvent(0,false);
        if(frame==29) {
            app.scaleRootClass_=2;app.scaleRootOctave_=4;app.scaleRootOffset_=-50;
            require(app.document_.tuning.rootCents==-900,"Root preview changed document");
        }
        if(frame==30) click(app.scaleRootApplyBox_);
        if(frame==33) {
            require(app.document_.tuning.rootCents==-750,"Named root application failed");
            require(app.document_.patterns==original.patterns && app.document_.referenceHz==original.referenceHz,"Root changed notes or project reference");
            app.restoreHistory(false);require(app.document_.tuning.rootCents==-900,"Root undo failed");
            app.restoreHistory(true);require(app.document_.tuning.rootCents==-750,"Root redo failed");
            auto path=app.user_/"named-root.cwv";saveProject(app.document_,path);require(loadProject(path)==app.document_,"Named root roundtrip failed");
            original=app.document_;
        }
        if(frame==35) click(app.scaleRootButtonBox_);
        if(frame==38) {app.scaleRootOffset_=50;click(app.scaleRootCancelBox_);}
        if(frame==41) {
            require(app.document_==original,"Root cancel modified document");
            std::cout<<"UI named root PASS: D4-50cent apply, unchanged notes/reference, undo/redo, save and cancel\n";
        }
        if(frame==43) click(app.scaleEditBox_);
        if(frame==44 || frame==49 || frame==54 || frame==57 || frame==60) io.AddMouseButtonEvent(0,false);
        if(frame==46) {
            strcpy_s(app.scaleEditorText_.data(),app.scaleEditorText_.size(),"Custom ratios\n3\n5/4\n3/2\n2/1\n");
            require(app.document_==original,"Scale draft changed document");
        }
        if(frame==48) click(app.scaleEditApplyBox_);
        if(frame==51) {
            require(app.document_.tuning.intervals==std::vector<std::string>{"5/4","3/2","2/1"},"Custom scale apply failed");
            require(app.document_.tuning.rootCents==-750 && app.document_.patterns==original.patterns,"Custom scale changed root or notes");
            app.restoreHistory(false);require(app.document_==original,"Custom scale undo failed");
            app.restoreHistory(true);
            auto path=app.user_/"custom-scale.cwv";saveProject(app.document_,path);
            require(loadProject(path)==app.document_,"Custom scale save failed");original=app.document_;
        }
        if(frame==53) click(app.scaleEditBox_);
        if(frame==56) {strcpy_s(app.scaleEditorText_.data(),app.scaleEditorText_.size(),"Broken\n1\n0/1\n");click(app.scaleEditApplyBox_);}
        if(frame==59) {require(app.document_==original,"Invalid scale changed document");click(app.scaleEditCancelBox_);}
        if(frame==62) {require(app.document_==original,"Scale cancel changed document");std::cout<<"UI custom scale PASS: apply, undo/redo, save, invalid rejection and cancel\n";}
    }
    std::filesystem::path recordingRecoveryFixture_;
    void recordingInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        if (frame == 1) {
            app.latencyProfiles_.clear();
            original = app.document_;
            app.seekBeat_ = 3;
            click(app.recordButtonBox_);
        }
        if (frame == 2 || frame == 6 || frame == 10)
            io.AddMouseButtonEvent(0, false);
        if (frame == 4) {
            require(app.recordingOpen_, "Recording modal did not open");
            app.audioSettings_.sampleRate = 48000;
            app.recordingAccompaniment_ = true;
            app.loop_ = false;
        }
        if (frame == 5)
            click(app.recordStartBox_);
        if (frame == 7) {
            if (!app.recorder_)
                throw std::runtime_error("Recording did not start: " + app.recordingError_);
            std::vector<float> input(4800);
            for (std::size_t i = 0; i < input.size(); ++i)
                input[i] = float(.4 * std::sin(2 * 3.141592653589793 * 431 * i / 48000));
            require(bool(app.headlessInput_),"Recording did not use duplex input bridge");
            std::array<float,9600> accompaniment{};
            auto cursor=app.engine_.position();
            app.headlessInput_->process(input.data(),accompaniment.data(),4800);
            require(app.headlessInput_->frames()==4800 && app.recorder_->frames()==4800,"Capture/playback callback frame count mismatch");
            require(app.engine_.position()==cursor+4800,"Accompaniment timeline did not advance");
            io.AddKeyEvent(ImGuiKey_Space, true);
        }
        if (frame == 8) {
            require(!app.recorder_ && !app.playing_ && !app.recordingPlayback_, "Space did not finish recording");
            io.AddKeyEvent(ImGuiKey_Space, false);
        }
        if((frame==20 || frame==28 || frame==52) && app.recordingFuture_.valid())app.recordingFuture_.wait(); // Test only: allow disk finalization and the modal layout to settle before mouse actions.

        if (frame == 22) {
            require(!app.recorder_ && !app.recordingFuture_.valid(), "Recording did not finish");
            require(!app.playing_ && !app.recordingPlayback_, "Accompaniment did not stop with take");

            require(app.document_.channels.size() == original.channels.size() + 1,
                    "Recorded audio track missing");
            const auto &clip = app.document_.clips.back();
            require(std::abs(clip.start.value() - 3) < 1e-9,
                    "Recorded clip moved from selected cursor");
            require(app.document_.patterns[0] == original.patterns[0],
                    "Recording modified original notes");
            require(std::filesystem::file_size(app.recordingPath_) > 4800 * sizeof(float),
                    "Recording WAV was not saved");
            app.restoreHistory(false);
            require(app.document_ == original, "Recording import cannot undo");
            app.restoreHistory(true);
            require(app.document_.channels.size() == original.channels.size() + 1,
                    "Recording redo failed");
            auto project = app.user_ / "recording-roundtrip.cwv";
            saveProject(app.document_, project);
            require(loadProject(project) == app.document_, "Recorded project roundtrip failed");
            auto recordedOnly = app.document_;
            for (std::size_t i = 0; i + 1 < recordedOnly.channels.size(); ++i)
                recordedOnly.channels[i].muted = true;
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(recordedOnly, app.base_, 48000);
            std::vector<float> output(10000);
            engine->seek(72000);
            engine->process(output.data(), 5000);
            require(std::any_of(output.begin(), output.end(),
                                [](float v) { return std::abs(v) > .001f; }),
                    "Recorded clip produced no audio");
            std::cout << "UI recording PASS: start/stop, WAV, clip cursor, original notes, "
                         "undo/redo, project and playback\n";
        }
        if (frame==23) {
            original=app.document_;
            app.recordingPath_=app.user_/("partial-recording-"+newId()+".wav");
            app.recordingBeat_=7;
            app.recorder_=std::make_unique<AudioRecorder>(app.recordingPath_,48000,1,100,2);
            float data[]{.25f,-.25f,.5f,-.5f};
            app.recorder_->push(data,2);
            app.recorder_->push(data,4);
            app.finishRecording();
        }
        if (frame==32) {
            require(app.recordingPartial_ && !app.recordingFuture_.valid(),"Failed take not retained");
            require(app.recordingResult_.frames==2 && app.recordingResult_.dropped==4,"Failed take statistics missing");
            require(app.document_==original,"Failed take auto-imported");
            click(app.recordRecoverBox_);
        }
        if (frame==33) io.AddMouseButtonEvent(0,false);
        if (frame==38) {
            require(!app.recordingPartial_ && app.document_.channels.size()==original.channels.size()+1,"Partial take recovery failed");
            require(app.document_.clips.back().start==Beat(7),"Recovered take lost origin");
            app.restoreHistory(false);require(app.document_==original,"Recovered take cannot undo");
            require(std::filesystem::exists(app.recordingPath_),"Recovery removed retained file");
            std::cout<<"UI recording recovery PASS: overflow, statistics, no automatic import, explicit recovery and undo\n";
        }
        if (frame==39) click(app.recordCopyPathBox_);
        if (frame==40) io.AddMouseButtonEvent(0,false);
        if (frame==41) {
            require(std::string(ImGui::GetClipboardText())==pathToUtf8(app.recordingPath_),"Recording path clipboard mismatch");
            require(app.document_==original,"Copy path changed document");
            std::cout<<"UI recording path PASS: actual copy button and clipboard roundtrip\n";
        }
        if(frame==42) {
            original=app.document_;
            app.recordingPath_=app.user_/("stop-recording-"+newId()+".wav");app.recordingBeat_=9;
            app.recorder_=std::make_unique<AudioRecorder>(app.recordingPath_,48000,1,100,64);
            float data[16]{};app.recorder_->push(data,16);
            app.stop();
            require(!app.recorder_ && app.recordingFuture_.valid(),"Transport stop left capture active");
        }
        if(frame==54) {
            require(!app.recordingFuture_.valid() && !app.recordingPartial_,"Stopped take did not finish");
            require(app.document_.channels.size()==original.channels.size()+1 && app.document_.clips.back().start==Beat(9),"Transport stop lost take position");
            app.restoreHistory(false);require(app.document_==original,"Stopped take cannot undo");
            std::cout<<"UI recording transport PASS: Space finishes accompaniment take; stop finishes input-only take\n";
        }
        if(frame==60){
            original=app.document_;std::filesystem::create_directories(app.user_/"recordings");recordingRecoveryFixture_=std::filesystem::absolute(app.user_/"recordings"/("Pending-"+newId()+".wav"));
            auto snapshot=recordingRecoveryFixture_;snapshot+=".project.cwv";saveProject(original,snapshot);
            AudioRecorder recorder(recordingRecoveryFixture_,44100,1,4096,4096,RecordingOrigin{11,pathToUtf8(snapshot.filename())});std::array<float,1024> data{};std::fill(data.begin(),data.end(),.25f);recorder.push(data.data(),1024);recorder.finish();
            click(app.recordingRecoveryListBox_);
        }
        if(frame==61)io.AddMouseButtonEvent(0,false);
        if(frame==62 && app.recordingRecoveryFuture_.valid())app.recordingRecoveryFuture_.wait();
        if(frame==64){require(app.recordingRecoveryOpen_ && !app.recordingOpen_,"Recovery entry did not leave recording modal");const auto found=std::find_if(app.recordingRecoveryRows_.begin(),app.recordingRecoveryRows_.end(),[&](const auto &r){return r.wav==recordingRecoveryFixture_;});require(found!=app.recordingRecoveryRows_.end(),"Pending take missing from recovery list");app.recordingRecoveryRow_=int(found-app.recordingRecoveryRows_.begin());}
        if(frame==65)click(app.recordingRecoveryStartBox_);
        if(frame==66)io.AddMouseButtonEvent(0,false);
        if(frame==67 && app.recordingRecoveryFuture_.valid())app.recordingRecoveryFuture_.wait();
        if(frame==69){require(app.recoveredRecording_ && app.recoveredRecording_->frames==1024 && app.recoveredRecording_->beat==11,"Recovery worker lost take frames/origin");app.documentUnsaved_=true;}
        if(frame==70)click(app.recordingRecoverySnapshotBox_);
        if(frame==71)io.AddMouseButtonEvent(0,false);
        if(frame==73){require(app.pendingProjectAction_==AppShell::ProjectAction::Open,"Snapshot open bypassed unsaved guard");app.resolveProjectAction(AppShell::SaveChoice::Discard);require(app.document_==original,"Recording snapshot changed original project");}
        if(frame==76)click(app.recordingRecoveryAddBox_);
        if(frame==77)io.AddMouseButtonEvent(0,false);
        if(frame==78 && app.recordingRecoveryFuture_.valid())app.recordingRecoveryFuture_.wait();
        if(frame==80){
            require(app.document_.channels.size()==original.channels.size()+1 && app.document_.clips.back().start==Beat(11),"Recovered recording not added at original beat");
            require(readRecordingTake(recordingJournalPath(recordingRecoveryFixture_)).acknowledged,"Imported recording still pending");
            const auto added=app.document_;app.restoreHistory(false);require(app.document_==original,"Recovered recording undo lost snapshot");app.restoreHistory(true);require(app.document_==added,"Recovered recording redo failed");
            app.saveTo(app.user_/"recovered-recording-ui.cwv");require(loadProject(app.user_/"recovered-recording-ui.cwv")==added,"Recovered recording save lost state");
            require(std::filesystem::exists(recordingRecoveryFixture_),"Recovery removed original WAV");
            std::cout<<"UI CRASH RECORDING RECOVERY PASS: menu, async copy, protected snapshot open, original beat, undo/redo, durable acknowledgement and save\n";
        }
        if(frame==84){
            original=app.document_;recordingRecoveryFixture_=std::filesystem::absolute(app.user_/"recordings"/("Startup-"+newId()+".wav"));AudioRecorder recorder(recordingRecoveryFixture_,48000,1,256,256,RecordingOrigin{13,{}});std::array<float,128> data{};recorder.push(data.data(),128);recorder.finish();app.recordingRecoveryOpen_=false;app.refreshRecordingRecovery(true);
        }
        if(frame==85 && app.recordingRecoveryFuture_.valid())app.recordingRecoveryFuture_.wait();
        if(frame==87){require(app.recordingRecoveryOpen_,"Startup recovery did not automatically open");const auto found=std::find_if(app.recordingRecoveryRows_.begin(),app.recordingRecoveryRows_.end(),[&](const auto &r){return r.wav==recordingRecoveryFixture_;});require(found!=app.recordingRecoveryRows_.end(),"Startup take absent");app.recordingRecoveryRow_=int(found-app.recordingRecoveryRows_.begin());}
        if(frame==89)click(app.recordingRecoveryKeepBox_);
        if(frame==90)io.AddMouseButtonEvent(0,false);
        if(frame==91 && app.recordingRecoveryFuture_.valid())app.recordingRecoveryFuture_.wait();
        if(frame==93){require(readRecordingTake(recordingJournalPath(recordingRecoveryFixture_)).acknowledged && std::filesystem::exists(recordingRecoveryFixture_) && app.document_==original,"Keep files changed project or removed audio");std::cout<<"UI STARTUP RECORDING RECOVERY PASS: automatic discovery, explicit keep-files acknowledgement, unchanged project\n";}
        auto hover=[&](auto b){io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);};
        if(frame==95){app.recordingRecoveryOpen_=false;hover(app.saveMenuBox_);}
        if(frame==96)click(app.saveMenuBox_);
        if(frame==98)hover(app.monitorMenuBox_);
        if(frame==97 || frame==100 || frame==104 || frame==113 || frame==128 || frame==132 || frame==137 || frame==147)io.AddMouseButtonEvent(0,false);
        if(frame==99){require(app.saveMenuOpen_,"Input monitoring save menu missing");click(app.monitorMenuBox_);}
        if(frame==102){require(app.inputPanelOpen_ && !app.inputSession_ && !app.headlessInput_,"Input started without explicit action");app.monitorRoute_=2;app.monitorDb_=-6;hover(app.monitorEnabledBox_);}
        if(frame==103)click(app.monitorEnabledBox_);
        if(frame==105)hover(app.monitorGainBox_);
        if(frame==106){require(app.monitorEnabled_,"Monitor checkbox did not enable");click(app.monitorGainBox_);}
        if(frame==107){io.AddMouseButtonEvent(0,false);io.AddKeyEvent(ImGuiMod_Ctrl,true);io.AddKeyEvent(ImGuiKey_A,true);}
        if(frame==108){io.AddKeyEvent(ImGuiKey_A,false);io.AddKeyEvent(ImGuiMod_Ctrl,false);io.AddInputCharactersUTF8("-9.0");io.AddKeyEvent(ImGuiKey_Enter,true);}
        if(frame==109)io.AddKeyEvent(ImGuiKey_Enter,false);
        if(frame==111)hover(app.monitorStartBox_);
        if(frame==112){require(std::abs(app.monitorDb_+9)<1e-9,"Monitor dB text input failed");click(app.monitorStartBox_);}
        if(frame==116){
            require(app.inputSession_ && app.inputRunning_ && app.headlessInput_ && app.enginePreviewing_,("Input monitor session failed: "+app.inputError_).c_str());
            std::array<float,513> input{};input.fill(.1f);std::array<float,1026> output{};
            app.headlessInput_->process(input.data(),output.data(),513);
            require(app.engine_.position()==0 && std::abs(output[0]-.1f*app.document_.masterGain*std::pow(10.f,-9.f/20))<1e-6,"Monitor routing/gain failed");
            app.document_.mixer[2].muted=true;app.engine_.updateMix(app.document_);app.headlessInput_->process(input.data(),output.data(),513);require(app.engine_.peak()==0,"Live Mixer mute did not silence input");app.document_.mixer[2].muted=false;app.engine_.updateMix(app.document_);
            app.play();app.headlessInput_->process(input.data(),output.data(),513);app.pause();const auto position=app.engine_.position();app.headlessInput_->process(input.data(),output.data(),513);
            require(app.paused_ && app.inputRunning_ && app.engine_.position()==position,"Pause stopped monitoring or moved notes");
            app.handleMidi(0x00643c90);app.handleMidi(0x00644090);require(app.midiPerformance_.voices()==2 && !app.midiMain_,"Paused monitor broke polyphonic MIDI audition");app.handleMidi(0x00003c80);app.handleMidi(0x00004080);require(app.midiPerformance_.voices()==0,"Paused audition left held MIDI notes");
            app.play();app.headlessInput_->process(input.data(),output.data(),513);require(app.engine_.position()==position+513,"Resume lost transport position");
            app.stop();require(!app.inputRunning_,"Structural stop kept callback active");
        }
        if(frame==118)hover(app.monitorStartBox_);
        if(frame==119)click(app.monitorStartBox_);
        if(frame==120)io.AddMouseButtonEvent(0,false);
        if(frame==123){require(app.inputRunning_ && app.headlessInput_,"Explicit input resume failed");std::array<float,64> input{};input.fill(.2f);std::array<float,128> output{};app.headlessInput_->process(input.data(),output.data(),64);app.setPlaybackCursor(2.75);require(app.inputRunning_ && app.engine_.position()==0 && app.seekBeat_==2.75,"Seeking stopped input-only monitoring");}
        if(frame==126)hover(app.monitorStopBox_);
        if(frame==127)click(app.monitorStopBox_);
        if(frame==129)hover(app.monitorStartBox_);
        if(frame==130){require(!app.inputSession_ && !app.inputRunning_ && !app.headlessInput_,"Close input retained capture session");click(app.monitorStartBox_);}
        if(frame==131)io.AddMouseButtonEvent(0,false);
        if(frame==132){app.inputPanelOpen_=false;hover(app.recordButtonBox_);}
        if(frame==133){require(app.inputRunning_,"Input restart failed");app.inputPanelOpen_=false;click(app.recordButtonBox_);}
        if(frame==134)io.AddMouseButtonEvent(0,false);
        if(frame==135)hover(app.recordStartBox_);
        if(frame==136){require(app.recordingOpen_,"Second recording modal missing");app.recordingAccompaniment_=false;click(app.recordStartBox_);}
        if(frame==139){require(app.recorder_ && app.headlessInput_ && app.recordingReturnInput_,"Monitoring session not carried into recording");bool blocked=false;try{app.capturePluginStates();}catch(const std::exception &){blocked=true;}require(blocked && app.recorder_ && app.inputRunning_,"State capture interrupted active recording");std::array<float,64> input{};input.fill(.15f);std::array<float,128> output{};app.headlessInput_->process(input.data(),output.data(),64);app.finishRecording();}
        if(frame==140 && app.recordingFuture_.valid())app.recordingFuture_.wait();
        if(frame==143){require(!app.recorder_ && !app.recordingFuture_.valid() && app.inputRunning_ && app.headlessInput_,"Monitoring not restored after dry take import");auto sample=SampleAsset::load(app.recordingPath_);require(sample.stereo.size()==128 && sample.stereo[0]==.15f,"Monitor gain written into WAV");app.inputPanelOpen_=true;hover(app.recordCloseBox_);}
        if(frame==144)click(app.recordCloseBox_);
        if(frame==145)io.AddMouseButtonEvent(0,false);
        if(frame==147)hover(app.monitorStopBox_);
        if(frame==148)click(app.monitorStopBox_);
        if(frame==149)io.AddMouseButtonEvent(0,false);
        if(frame==150){require(!app.inputSession_ && !app.headlessInput_,"Final input cleanup failed");std::cout<<"UI INPUT MONITOR PASS: explicit menu/start, checkbox, numeric dB, Mixer mute, shared dry capture, paused transport, resume, close and post-record restore\n";}
        if(frame==151)hover(app.monitorStartBox_);
        if(frame==152)click(app.monitorStartBox_);
        if(frame==153 || frame==156 || frame==161 || frame==170 || frame==181 || frame==186 || frame==191 || frame==195 || frame==205)io.AddMouseButtonEvent(0,false);
        if(frame==154)hover(app.latencyEntryBox_);
        if(frame==155)click(app.latencyEntryBox_);
        if(frame==158){require(app.latencyPanelOpen_ && !app.latencyProbe_,"Latency panel missing or input test started automatically");}
        if(frame==159)hover(app.latencyStartBox_);
        if(frame==160)click(app.latencyStartBox_);
        if(frame==163){require(app.latencyProbe_ && app.headlessInput_ && app.inputRunning_,"Explicit latency test did not start");driveSyntheticLoopback(*app.headlessInput_,48000,137);}
        if(frame==165 && app.latencyFuture_.valid())app.latencyFuture_.wait();
        if(frame==167){require(app.latencyMeasurement_ && app.latencyMeasurement_->stable && app.latencyMeasurement_->frames==137 && app.inputRunning_,"Loopback analysis or monitor restore failed");}
        if(frame==168)hover(app.latencyApplyBox_);
        if(frame==169)click(app.latencyApplyBox_);
        if(frame==172){require(!app.latencyProfiles_.empty() && app.latencyProfiles_.front().measured && app.latencyProfiles_.front().advanceFrames==137 && app.latencyProfiles_.front().device==app.latencyDeviceKey(),"Measured latency profile not saved");}
        if(frame==173)hover(app.latencyManualBox_);
        if(frame==174)click(app.latencyManualBox_);
        if(frame==175){io.AddMouseButtonEvent(0,false);io.AddKeyEvent(ImGuiMod_Ctrl,true);io.AddKeyEvent(ImGuiKey_A,true);}
        if(frame==176){io.AddKeyEvent(ImGuiKey_A,false);io.AddKeyEvent(ImGuiMod_Ctrl,false);io.AddInputCharactersUTF8("-5");io.AddKeyEvent(ImGuiKey_Enter,true);}
        if(frame==177)io.AddKeyEvent(ImGuiKey_Enter,false);
        if(frame==179)hover(app.latencySaveBox_);
        if(frame==180)click(app.latencySaveBox_);
        if(frame==183){require(!app.latencyProfiles_.empty() && !app.latencyProfiles_.front().measured && app.latencyProfiles_.front().advanceFrames==-5,"Manual signed frame input failed");}
        if(frame==184)hover(app.latencyApplyBox_);
        if(frame==185)click(app.latencyApplyBox_);
        if(frame==188){require(loadLatencyProfiles(app.user_/"recording-latency.json").at(0).advanceFrames==137,"Saved measured profile roundtrip failed");app.latencyPanelOpen_=app.inputPanelOpen_=false;app.seekBeat_=0;app.document_.mixer[0].limiterEnabled=true;app.document_.mixer[0].limiterLookaheadMs=1;original=app.document_;}
        if(frame==189)hover(app.recordButtonBox_);
        if(frame==190)click(app.recordButtonBox_);
        if(frame==193){require(app.recordingOpen_,"Compensated recording modal missing");app.recordingAccompaniment_=true;hover(app.recordStartBox_);}
        if(frame==194)click(app.recordStartBox_);
        if(frame==197){require(app.recorder_ && app.headlessInput_,"Compensated take did not start");std::array<float,1000> input{};input[185]=.25f;std::array<float,2000> output{};app.headlessInput_->process(input.data(),output.data(),1000);app.finishRecording();}
        if(frame==198){require(app.recorder_ && app.recordingPostroll_ && !app.recordingFuture_.valid(),"Stop did not request latency post-roll");std::array<float,64> input{};std::array<float,128> output{};app.headlessInput_->process(input.data(),output.data(),64);require(app.recorder_->frames()==1064 && app.headlessInput_->recordingPhase()==RecordingPhase::Postroll && app.engine_.position()==1000,"Partial tail advanced cut position or ended early");}
        if(frame==199){std::array<float,256> input{};input[120]=.125f;std::array<float,512> output{};app.headlessInput_->process(input.data(),output.data(),256);require(app.recorder_->frames()==1185 && !app.recorder_->accepting(),"Tail did not stop at exact compensated input frame");}
        if(frame==200 && app.recordingFuture_.valid())app.recordingFuture_.wait();
        if(frame==201){
            require(!app.recordingFuture_.valid() && !app.recordingPartial_,"Compensated take did not import");const auto &channel=app.document_.channels.back();require(app.document_.clips.back().start==Beat(0) && std::size_t(channel.sampler.startSeconds*48000)==185,"Compensated take lost project-zero trim");
            auto dry=SampleAsset::load(app.recordingPath_);require(dry.frames()==1185 && dry.stereo[370]==.25f && dry.stereo[2368]==.125f,"Compensation changed raw WAV");const auto take=readRecordingTake(recordingJournalPath(app.recordingPath_));require(take.compensationFrames==185 && take.sourceOffsetSeconds==185./48000 && take.acknowledged,"Compensation missing from checkpoint");
            const auto added=app.document_;app.restoreHistory(false);require(app.document_==original,"Compensated take cannot undo");app.restoreHistory(true);require(app.document_==added,"Compensated take cannot redo");app.saveTo(app.user_/"compensated-recording.cwv");require(loadProject(app.user_/"compensated-recording.cwv")==added,"Compensated take save changed trim");
            auto only=added;for(auto &c:only.channels)c.muted=true;only.channels.back().muted=false;auto audible=std::make_unique<AudioEngine>();audible->prepare(only,app.base_,48000);std::array<float,512> audio{};audible->process(audio.data(),256);require(audible->latencyFrames()==48 && std::abs(audio[96])>.01,"Compensated onset did not play at the compensated output frame");
            require(std::llround(TempoMap(app.document_).secondsAt(app.document_.clips.back().length.value())*48000)==1000,"Tail compensation shortened the musical recording");
            require(app.latencyProfiles_.front().advanceFrames==137,"Mixer latency was saved into the hardware profile");
            std::cout<<"UI LATENCY CALIBRATION PASS: explicit probe, synthetic loopback, analysis, measured/manual profile, frame input, dry WAV, compensated onset, checkpoint, undo/redo and save\n";
            hover(app.recordCloseBox_);
        }
        if(frame==204)click(app.recordCloseBox_);
        if(frame==208){app.closeInputSession();app.latencyProfiles_.clear();app.inputPanelOpen_=app.latencyPanelOpen_=false;}
        if(frame==209){app.startLatencyCalibration();std::array<float,32> input{};std::array<float,64> output{};app.headlessInput_->process(input.data(),output.data(),32);app.stop();require(!app.latencyProbe_ && !app.inputRunning_ && !app.latencyFuture_.valid(),"Stop left calibration callback attached");}
        if(frame==210)app.closeInputSession();
        auto punchSample=[](unsigned frame){return float(int(frame%8192)-4096)/8192.f;};
        auto feedPunch=[&](unsigned first,unsigned count){std::vector<float> input(count),output(std::size_t(count)*2);for(unsigned i=0;i<count;++i)input[i]=punchSample(first+i);app.headlessInput_->process(input.data(),output.data(),count);};
        if(frame==212){app.document_.mixer[0].limiterEnabled=false;app.latencyProfiles_.clear();app.document_.loopRange=true;app.document_.loopStart=Beat(1);app.document_.loopEnd=Beat(2);app.seekBeat_=0;app.loop_=true;hover(app.recordButtonBox_);}
        if(frame==213)click(app.recordButtonBox_);
        if(frame==214 || frame==218 || frame==222 || frame==234 || frame==248 || frame==258 || frame==263 || frame==270 || frame==276 || frame==281)io.AddMouseButtonEvent(0,false);
        if(frame==216)hover(app.punchEnableBox_);
        if(frame==217)click(app.punchEnableBox_);
        if(frame==219)require(app.recordingPunchEnabled_ && app.recordingAccompaniment_ && !app.loop_,"Punch did not enable linear accompaniment");
        if(frame==220)hover(app.punchRangeBox_);
        if(frame==221)click(app.punchRangeBox_);
        if(frame==224)require(app.punchInBeat_==1 && app.punchOutBeat_==2,"Punch did not use loop selection");
        if(frame==225)hover(app.punchOutBox_);
        if(frame==226)click(app.punchOutBox_);
        if(frame==227){io.AddMouseButtonEvent(0,false);io.AddKeyEvent(ImGuiMod_Ctrl,true);io.AddKeyEvent(ImGuiKey_A,true);}
        if(frame==228){io.AddKeyEvent(ImGuiKey_A,false);io.AddKeyEvent(ImGuiMod_Ctrl,false);io.AddInputCharactersUTF8("2.5");io.AddKeyEvent(ImGuiKey_Enter,true);}
        if(frame==229)io.AddKeyEvent(ImGuiKey_Enter,false);
        if(frame==232){original=app.document_;hover(app.recordStartBox_);}
        if(frame==233)click(app.recordStartBox_);
        if(frame==236){require(app.recorder_ && app.recordingPunchActive_ && app.headlessInput_,("Punch did not arm: "+app.recordingError_+"; buttonY="+std::to_string(app.recordStartBox_[1])+"; in/out="+std::to_string(app.punchInBeat_)+"/"+std::to_string(app.punchOutBeat_)).c_str());const auto window=app.headlessInput_->recordingWindow();require(window.first==24000 && window.last==60000,"Punch window compiled incorrectly");feedPunch(0,20000);require(app.recorder_->frames()==0 && app.headlessInput_->recordingPhase()==RecordingPhase::Waiting,"Punch wrote pre-roll audio");}
        if(frame==238){feedPunch(20000,12513);require(app.recorder_->frames()==8513 && app.headlessInput_->recordingPhase()==RecordingPhase::Capturing,"Punch In callback split failed");}
        if(frame==240){feedPunch(32513,30000);require(app.recorder_->frames()==36000 && !app.recorder_->accepting() && app.headlessInput_->recordingPhase()==RecordingPhase::Complete,"Punch Out callback split failed");}
        if(frame==241 && app.recordingFuture_.valid())app.recordingFuture_.wait();
        if(frame==244){
            require(!app.recorder_ && !app.recordingFuture_.valid() && !app.recordingPartial_ && !app.playing_,"Punch did not finish/import");const auto &clip=app.document_.clips.back();require(clip.start==Beat(1) && app.document_.channels.back().sampler.startSeconds==0,"Zero-latency Punch used playback origin");
            auto sample=SampleAsset::load(app.recordingPath_);require(sample.frames()==36000 && sample.stereo[0]==punchSample(24000) && sample.stereo.back()==punchSample(59999),"Punch WAV contains data outside selected range");const auto take=readRecordingTake(recordingJournalPath(app.recordingPath_));require(take.placementSpecified && take.compensationFrames==0 && take.beat==1 && take.acknowledged,"Punch target checkpoint missing");
            require(app.document_.patterns.front()==original.patterns.front(),"Punch changed existing notes");const auto added=app.document_;app.restoreHistory(false);require(app.document_==original,"Punch cannot undo");app.restoreHistory(true);require(app.document_==added,"Punch cannot redo");app.saveTo(app.user_/"punch-recording.cwv");require(loadProject(app.user_/"punch-recording.cwv")==added,"Punch save lost placement");
            std::cout<<"UI PUNCH RECORDING PASS: checkbox, loop selection, numeric Out, pre-roll, sample-exact In/Out, auto stop/import, zero-latency target, raw WAV, undo/redo and save\n";
        }
        if(frame==246){app.punchInBeat_=2;app.punchOutBeat_=3;app.seekBeat_=0;original=app.document_;hover(app.recordStartBox_);}
        if(frame==247)click(app.recordStartBox_);
        if(frame==250){require(app.recorder_ && app.headlessInput_->recordingPhase()==RecordingPhase::Waiting,"Cancellation Punch did not arm");feedPunch(0,64);io.AddKeyEvent(ImGuiKey_Space,true);}
        if(frame==251)io.AddKeyEvent(ImGuiKey_Space,false);
        if(frame==252 && app.recordingFuture_.valid())app.recordingFuture_.wait();
        if(frame==254){require(!app.recordingFuture_.valid() && !app.recordingPartial_ && app.document_==original && readRecordingTake(recordingJournalPath(app.recordingPath_)).acknowledged,"Pre-Punch cancel changed project or left empty recovery");std::cout<<"UI PUNCH CANCEL PASS: Space cancels waiting capture without empty take import\n";}
        if(frame==256){app.document_.mixer[0].limiterEnabled=true;app.document_.mixer[0].limiterLookaheadMs=1;app.latencyProfiles_=loadLatencyProfiles(app.user_/"recording-latency.json");app.punchInBeat_=1;app.punchOutBeat_=2.5;app.seekBeat_=0;original=app.document_;hover(app.recordStartBox_);}
        if(frame==257)click(app.recordStartBox_);
        if(frame==260){require(app.recorder_ && app.headlessInput_->recordingWindow().first==24185 && app.headlessInput_->recordingWindow().last==60185,"Punch did not shift input window by hardware plus Mixer latency");feedPunch(0,30000);require(app.recorder_->frames()==5815,"Compensated Punch frame count wrong");}
        if(frame==261)hover(app.recordStopBox_);
        if(frame==262)click(app.recordStopBox_);
        if(frame==264 && app.recordingFuture_.valid())app.recordingFuture_.wait();
        if(frame==266){require(!app.recordingFuture_.valid() && !app.recordingPartial_ && app.document_.clips.back().start==Beat(1),"Early stop lost Punch target");auto sample=SampleAsset::load(app.recordingPath_);require(sample.frames()==5815 && sample.stereo[0]==punchSample(24185) && sample.stereo.back()==punchSample(29999),"Early stop recorded wrong compensated input");const auto take=readRecordingTake(recordingJournalPath(app.recordingPath_));require(take.compensationFrames==185 && take.sourceOffsetSeconds==0,"Punch compensation applied twice");std::cout<<"UI COMPENSATED PUNCH PASS: input delay window, early stop, exact samples and unchanged target beat\n";}
        if(frame==268){app.punchInBeat_=3;app.punchOutBeat_=2;original=app.document_;hover(app.recordStartBox_);}
        if(frame==269)click(app.recordStartBox_);
        if(frame==272){require(!app.recorder_ && !app.recordingFuture_.valid() && !app.inputRunning_ && !app.inputSession_ && !app.playing_ && app.document_==original && !app.recordingError_.empty(),"Invalid Punch started capture or changed project");}
        if(frame==274)hover(app.punchEnableBox_);
        if(frame==275)click(app.punchEnableBox_);
        if(frame==278)require(!app.recordingPunchEnabled_,"Punch checkbox cannot be disabled");
        if(frame==279)hover(app.recordCloseBox_);
        if(frame==280)click(app.recordCloseBox_);
        if(frame==283){app.latencyProfiles_.clear();app.stop();std::cout<<"UI PUNCH RANGE GUARD PASS: invalid bounds preserve project and leave capture stopped\n";}
        if(frame==284){app.recordingPunchEnabled_=true;app.punchInBeat_=1;app.punchOutBeat_=2.5;app.firstBeat_=0;app.playlistVisible_=true;}
        if(frame==285)app.recordingPunchEnabled_=false;
        if(frame==286){app.latencyProfiles_=loadLatencyProfiles(app.user_/"recording-latency.json");app.document_.mixer[0].limiterEnabled=true;app.document_.mixer[0].limiterLookaheadMs=1;app.seekBeat_=0;original=app.document_;hover(app.recordButtonBox_);}
        if(frame==287)click(app.recordButtonBox_);
        if(frame==288 || frame==291 || frame==297 || frame==307)io.AddMouseButtonEvent(0,false);
        if(frame==289)hover(app.recordStartBox_);
        if(frame==290)click(app.recordStartBox_);
        if(frame==293){require(app.recorder_ && app.headlessInput_,"Forced-tail take did not start");feedPunch(0,200);io.AddKeyEvent(ImGuiKey_Space,true);}
        if(frame==294){io.AddKeyEvent(ImGuiKey_Space,false);require(app.recorder_ && app.recordingPostroll_ && !app.recordingFuture_.valid(),"Space did not request tail before finalizing");}
        if(frame==295)hover(app.recordStopBox_);
        if(frame==296)click(app.recordStopBox_);
        if(frame==298 && app.recordingFuture_.valid())app.recordingFuture_.wait();
        if(frame==300){require(!app.recorder_ && !app.recordingFuture_.valid() && app.recordingPartial_ && !app.recordingError_.empty() && app.document_==original,"Forced stop silently imported an incomplete tail");require(SampleAsset::load(app.recordingPath_).frames()==200 && !readRecordingTake(recordingJournalPath(app.recordingPath_)).acknowledged,"Forced stop lost retained audio or recovery");std::cout<<"UI FORCED POSTROLL PASS: Space requests tail; explicit immediate stop retains partial WAV and checkpoint without project import\n";}
        if(frame==303){acknowledgeRecording(recordingJournalPath(app.recordingPath_));app.recordingPartial_=false;app.recordingSeconds_=1;app.seekBeat_=0;}
        if(frame==305)hover(app.recordStartBox_);
        if(frame==306)click(app.recordStartBox_);
        if(frame==309){require(app.recorder_ && app.headlessInput_,"Automatic-tail take did not start");feedPunch(0,48300);require(app.recorder_->frames()==48185 && !app.recorder_->accepting() && app.engine_.position()==48000,"Maximum duration omitted tail or advanced cut position");}
        if(frame==311 && app.recordingFuture_.valid())app.recordingFuture_.wait();
        if(frame==313){require(!app.recordingFuture_.valid() && !app.recordingPartial_ && app.document_.channels.size()==original.channels.size()+1,"Automatic-tail take did not import");require(SampleAsset::load(app.recordingPath_).frames()==48185 && std::llround(TempoMap(app.document_).secondsAt(app.document_.clips.back().length.value())*48000)==48000,"Maximum duration lost compensated musical tail");std::cout<<"UI AUTOMATIC POSTROLL PASS: duration cut, exact extra frames and full musical duration\n";}

    }
    std::array<float,4> isolatedSliderBox_{},isolatedTakeBox_{};
    void isolatedControlsPanel(AppShell &app,int frame){
        if(frame<20 || frame>42)return;
        ImGui::SetNextWindowPos(ImVec2(650,80),ImGuiCond_Always);ImGui::SetNextWindowSize(ImVec2(530,730),ImGuiCond_Always);
        ImGui::Begin("Isolated controls verification",nullptr,ImGuiWindowFlags_NoSavedSettings);
        app.pluginPanel();isolatedSliderBox_=app.pluginParameterBox_;isolatedTakeBox_=app.pluginTakeStartBox_;
        ImGui::End();
    }
    void audioSettingsInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        if (frame == 1) {
            original = app.document_;
            click(app.audioButtonBox_);
        }
        if (frame == 2)
            io.AddMouseButtonEvent(0, false);
        if (frame == 3) {
            require(app.audioSettingsOpen_, "Audio settings popup failed to open");
            app.audioDraft_ = {"", 44100, 512};
            app.isolatePluginsDraft_=true;
            app.preparedDocument_ = std::make_shared<const Document>(app.document_);
            app.seekBeat_ = 2.5;
        }
        if (frame == 6)
            click(app.audioApplyBox_);
        if (frame == 7)
            io.AddMouseButtonEvent(0, false);
        if (frame == 8) {
            require(app.audioSettings_.sampleRate == 44100 &&
                        app.audioSettings_.bufferFrames == 512,
                    "Audio settings apply failed");
            require(!app.preparedDocument_, "Stale playback sample-rate cache retained");
            require(app.document_ == original && app.seekBeat_ == 2.5,
                    "Device settings changed notes or cursor");
            require(app.isolatePlugins_ && std::filesystem::is_regular_file(app.pluginWorkerExecutable()),"Isolation option not applied");
            app.audioSettings_ = {};app.isolatePlugins_=false;
            app.loadAudioSettings();
            require(app.isolatePlugins_,"Isolation option not persisted");
            require(app.audioSettings_.sampleRate == 44100 &&
                        app.audioSettings_.bufferFrames == 512,
                    "Audio settings were not persisted");
            std::cout << "UI audio settings PASS: popup, apply, cache reset, cursor, persistence\n";
        }
        if(frame==10){
            const auto fixture=app.pluginWorkerExecutable().parent_path()/"CentweaveTestSynth.clap";
            app.addPluginFromPath(fixture);app.ensurePluginPreview();
            auto *plugin=app.engine_.instrument(app.channelIndex_);
            require(plugin && plugin->latencyFrames()==576,"GUI isolation did not select remote plugin");
            require(app.engine_.previewNote(77,app.channelIndex_,440,.8,true),"GUI isolated preview rejected");
            bool audible=false;std::array<float,512> audio{};
            for(unsigned block=0;block<10;++block){app.engine_.process(audio.data(),256);for(auto sample:audio)audible|=std::abs(sample)>1e-5;std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(audible && !app.engine_.takePluginProcessingError(),"GUI isolated preview failed");
            app.stop();app.capturePluginStates();
            app.prepareKeyboardAudition();
            require(app.auditionEngine_.instrument(0) && app.auditionEngine_.instrument(0)->latencyFrames()==576,"Keyboard audition bypassed isolation");
            app.stop();
            std::cout<<"UI isolation PASS: preferences, add plugin, preview audio, state capture and keyboard audition\n";
        }
        if(frame==11){
            const auto executable=app.pluginWorkerExecutable();
            const auto gui=executable.parent_path().parent_path().parent_path()/"test-plugins"/executable.parent_path().filename()/"CentweaveGuiSynth.clap";
            const auto count=app.document_.channels.size();
            const auto guiPath=pathToUtf8(gui);app.dropFile(guiPath.c_str(),0,0);
            require(app.document_.channels.size()==count+1 && app.enginePreviewing_,"Auto editor lost channel or preview");
            require(app.status_=="Plugin added; editor opened.","Plugin editor did not automatically open");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            auto *plugin=app.engine_.instrument(app.channelIndex_);require(plugin,"Auto editor plugin missing");
            const auto values=plugin->parameters();require(values.size()==1 && std::abs(values[0].value-.83)<1e-12,"Auto editor timer/resize/close did not run");
            app.stop();app.capturePluginStates();
            require(!app.document_.channels.back().pluginState.empty(),"Auto editor state not captured");
            std::cout<<"UI auto editor PASS: new channel, remote editor opened, resize/close callback and state preserved\n";
        }
        if(frame==12){
            const auto executable=app.pluginWorkerExecutable();
            const auto crash=executable.parent_path().parent_path().parent_path()/"test-plugins"/executable.parent_path().filename()/"CentweaveCrashSynth.clap";
            app.addPluginFromPath(crash);std::array<float,512> audio{};
            for(unsigned block=0;block<8;++block){app.engine_.process(audio.data(),256);std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            original=app.document_;
        }
        if(frame==13){
            require(app.pluginFailure_ && !app.playing_ && !app.enginePreviewing_ && !app.preparedDocument_,"Remote crash did not invalidate GUI playback");
            require(!app.engine_.instrument(0) && !app.auditionEngine_.instrument(0),"Failed instances retained");
            require(app.document_==original,"Remote crash changed project");
            const auto output=app.user_/("plugin-crash-save-"+newId()+".cwv");app.saveTo(output);
            require(loadProject(output)==app.document_,"Cannot save after remote plugin crash");
            std::cout<<"UI crash recovery PASS: parent survives, failed workers discarded, last project state retained and save succeeds\n";
            click(app.pluginReloadBox_);
        }
        if(frame==14)io.AddMouseButtonEvent(0,false);
        if(frame==15){
            require(app.playing_ && !app.pluginFailure_,"Reload button did not rebuild playback");
            std::array<float,512> audio{};
            for(unsigned block=0;block<8;++block){app.engine_.process(audio.data(),256);std::this_thread::sleep_for(std::chrono::milliseconds(2));}
        }
        if(frame==16){
            require(app.pluginFailure_ && !app.playing_ && !app.preparedDocument_ && !app.engine_.instrument(0),"Repeated crash retained stale playback");
            require(app.document_==original,"Repeated crash changed project");
            const auto before=app.document_;app.document_.channels.pop_back();app.channelIndex_=0;app.changed(before);
            click(app.pluginReloadBox_);
        }
        if(frame==17)io.AddMouseButtonEvent(0,false);
        if(frame==18){
            require(app.playing_ && !app.pluginFailure_,"Healthy reload did not resume playback");
            require(app.engine_.instrument(1) && app.engine_.instrument(1)->latencyFrames()==576,"Healthy remote instance not rebuilt");
            bool audible=false;std::array<float,512> audio{};
            for(unsigned block=0;block<10;++block){app.engine_.process(audio.data(),256);for(auto value:audio)audible|=std::abs(value)>1e-5;std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(audible && !app.engine_.takePluginProcessingError(),"Healthy reload silent or retained failed process");
            app.stop();
            const auto values=app.engine_.instrument(app.document_.channels.size()-1)->parameters();
            require(values.size()==1 && std::abs(values[0].value-.83)<1e-12,"Healthy reload lost last captured native state");
            app.capturePluginStates();
            std::cout<<"UI repeated recovery PASS: actual reload button, second crash, remove faulty channel, healthy reload and state capture\n";
        }

        auto advance=[&](unsigned n=2048){std::array<float,512> audio{};for(unsigned f=0;f<n;){const auto count=std::min(256u,n-f);app.engine_.process(audio.data(),count);require(!app.engine_.takePluginProcessingError(),"Isolated live GUI audio failed");f+=count;std::this_thread::sleep_for(std::chrono::milliseconds(3));}};
        if(frame==20){
            app.stop();app.document_=Document{};app.history_=History{};app.preparedDocument_.reset();app.isolatePlugins_=true;app.channelIndex_=0;app.seekBeat_=0;app.loop_=false;app.pluginWriteMode_=0;app.pluginRecordOutput_=false;
            const auto fixture=app.base_/"CentweaveTestSynth.clap";auto &channel=app.document_.channels[0];channel.kind="clap";channel.asset=pathToUtf8(fixture);channel.mixer=1;
            app.document_.patterns[0].notes={{"live-isolated-note",Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,431},.7,channel.id}};app.document_.clips[0].length=Beat(8);app.document_.mixer[1].effects.push_back({"live-isolated-effect",pathToUtf8(fixture),{},0,true});original=app.document_;app.play();advance();require(app.playing_ && app.engine_.latencyFrames()==1152,"Live GUI did not use isolated source and effect");
        }
        if(frame==21)io.AddMousePosEvent((isolatedTakeBox_[0]+isolatedTakeBox_[2])*.5f,(isolatedTakeBox_[1]+isolatedTakeBox_[3])*.5f);
        if(frame==22){require(isolatedTakeBox_[2]>isolatedTakeBox_[0] && isolatedSliderBox_[2]>isolatedSliderBox_[0],"Live controls not visible while playing");click(isolatedTakeBox_);}
        if(frame==23){io.AddMouseButtonEvent(0,false);advance();}
        if(frame==24){require(app.pluginTake_ && !app.pluginTakeOutput_ && app.eqTakeBus_==SIZE_MAX,("Remote host-control take did not arm after button release; status="+app.status_).c_str());io.AddMousePosEvent(isolatedSliderBox_[0]+(isolatedSliderBox_[2]-isolatedSliderBox_[0])*.3f,(isolatedSliderBox_[1]+isolatedSliderBox_[3])*.5f);io.AddMouseButtonEvent(0,true);}
        if(frame==25){advance();io.AddMousePosEvent(isolatedSliderBox_[0]+(isolatedSliderBox_[2]-isolatedSliderBox_[0])*.9f,(isolatedSliderBox_[1]+isolatedSliderBox_[3])*.5f);}
        if(frame==26){advance();io.AddMouseButtonEvent(0,false);}
        if(frame==27){
            advance();require(app.playing_ && app.pluginTake_ && !app.pluginTake_->failed(),"Isolated slider interrupted playback or invalidated take");const auto snapshot=app.engine_.instrument(0)->parameterSnapshot();require(snapshot.size()==1 && snapshot[0].value>.75,"Mouse slider did not reach isolated worker");app.pause();require(!app.pluginTake_ && !app.document_.automation.empty(),"Host Touch take not committed");require(app.document_.patterns==original.patterns,"Isolated live controls changed notes");
            app.saveTo(app.user_/"isolated-live-touch.cwv");require(loadProject(app.user_/"isolated-live-touch.cwv")==app.document_,"Isolated live source state did not save");const auto recorded=app.document_;app.restoreHistory(false);require(app.document_.automation.empty(),"Touch take was not a single Undo");app.restoreHistory(true);require(app.document_.automation==recorded.automation,"Touch Redo lost points");std::cout<<"UI ISOLATED LIVE TOUCH PASS: actual slider drag/release, continuous playback, queued value, one Undo/Redo and save\n";
        }
        if(frame==30){
            app.play();advance();app.pluginWriteMode_=1;app.pluginRecordOutput_=false;app.startPluginAutomationTake(1,0);app.captureEffectAutomation(1,0,PluginEditKind::Begin,0);app.captureEffectAutomation(1,0,PluginEditKind::Value,0,.15);require(app.engine_.effect(1,0)->setLiveParameter(0,.15),"Isolated effect live control rejected");advance();app.captureEffectAutomation(1,0,PluginEditKind::End,0);require(app.playing_ && app.pluginTake_ && !app.pluginTake_->failed(),"Isolated effect Write stopped playback");
        }
        if(frame==32){
            advance();app.pause();require(!app.pluginTake_ && app.document_.automation.size()==2,"Effect Write take did not commit");const auto &lane=app.document_.automation.back();require(lane.channelId=="live-isolated-effect" && lane.parameter=="plugin:0" && std::any_of(lane.points.begin(),lane.points.end(),[](const auto &p){return std::abs(p.value-.15)<1e-12;}),"Isolated effect automation target/value wrong");
            app.saveTo(app.user_/"isolated-live-effect.cwv");require(loadProject(app.user_/"isolated-live-effect.cwv")==app.document_,"Isolated effect save differs");auto values=app.engine_.effect(1,0)->parameters();require(std::abs(values[0].value-.15)<1e-12,"Saved effect lost latest queued value");std::cout<<"UI ISOLATED LIVE EFFECT PASS: Write take, source/effect isolation, value confirmed by SDK and project save\n";
        }
        if(frame==34){app.stop();app.pluginWriteMode_=0;}
    }
    void projectActionsInput(AppShell &app, int frame) {
        // Let input trickling and popup focus settle between discrete events.
        if(frame>=14){if((frame-14)%3!=0)return;frame=14+(frame-14)/3;}
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        if (frame == 1) {
            original = app.document_;
            click(app.saveMenuBox_);
        }
        if (frame == 2)
            io.AddMouseButtonEvent(0, false);
        if (frame == 3) {
            require(app.saveMenuOpen_, "Save resource menu did not open");
            io.AddMousePosEvent(20, 20);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 4)
            io.AddMouseButtonEvent(0, false);
        if (frame == 5) {
            require(!app.saveMenuOpen_, "Save menu did not close on outside click");
            click(app.exportButtonBox_);
        }
        if (frame == 6)
            io.AddMouseButtonEvent(0, false);
        if (frame == 7) {
            require(app.exportSettingsOpen_, "Export settings did not open");
        }
        if (frame == 8) {
            io.AddMousePosEvent(app.exportTailBox_[0] + 20,
                                (app.exportTailBox_[1] + app.exportTailBox_[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 9) {
            io.AddMouseButtonEvent(0, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
        }
        if (frame == 10) {
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddInputCharactersUTF8("6.5");
        }
        if (frame == 11)
            io.AddKeyEvent(ImGuiKey_Enter, true);
        if (frame == 12)
            io.AddKeyEvent(ImGuiKey_Enter, false);
        if (frame == 13) {
            if (std::abs(app.exportTailSeconds_ - 6.5) >= 1e-9)
                throw std::runtime_error(
                    "Export tail text entry failed: " + std::to_string(app.exportTailSeconds_) +
                    " box=" + std::to_string(app.exportTailBox_[0]) + "," +
                    std::to_string(app.exportTailBox_[1]));
            require(app.document_ == original, "Export settings changed musical document");
            std::cout << "UI project actions PASS: save menu, export popup, typed tail, unchanged "
                         "document\n";
        }
        if(frame==14){io.AddMousePosEvent(app.exportAutoTailBox_[0]+10,(app.exportAutoTailBox_[1]+app.exportAutoTailBox_[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==15)io.AddMouseButtonEvent(0,false);
        auto inputAt=[&](auto box){io.AddMousePosEvent(box[0]+20,(box[1]+box[3])/2);io.AddMouseButtonEvent(0,true);};
        if(frame==18){require(app.exportAutomaticTail_,(std::string("Automatic tail checkbox not enabled; popup=")+std::to_string(app.exportSettingsOpen_)).c_str());inputAt(app.exportSilenceDbBox_);}
        if(frame==19 || frame==25){io.AddMouseButtonEvent(0,false);io.AddKeyEvent(ImGuiMod_Ctrl,true);io.AddKeyEvent(ImGuiKey_A,true);}
        if(frame==20 || frame==26){io.AddKeyEvent(ImGuiMod_Ctrl,false);io.AddKeyEvent(ImGuiKey_A,false);io.AddInputCharactersUTF8(frame==20?"-84":"2.25");}
        if(frame==21 || frame==27)io.AddKeyEvent(ImGuiKey_Enter,true);
        if(frame==22 || frame==28)io.AddKeyEvent(ImGuiKey_Enter,false);
        if(frame==23)require(std::abs(app.exportSilenceDb_+84)<1e-9,"Tail threshold text entry failed");
        if(frame==24)inputAt(app.exportSilenceSecondsBox_);
        if(frame==29){require(std::abs(app.exportSilenceSeconds_-2.25)<1e-9,(std::string("Tail window text entry failed: ")+std::to_string(app.exportSilenceSeconds_)).c_str());click(app.exportAutoTailBox_);}
        if(frame==30)io.AddMouseButtonEvent(0,false);
        if(frame==31){require(!app.exportAutomaticTail_,"Automatic tail checkbox not disabled");io.AddMousePosEvent(20,20);io.AddMouseButtonEvent(0,true);}
        if(frame==32)io.AddMouseButtonEvent(0,false);
        if(frame==33){require(!app.exportSettingsOpen_,"Export popup failed outside close");click(app.exportButtonBox_);}
        if(frame==34)io.AddMouseButtonEvent(0,false);
        if(frame==35)click(app.exportAutoTailBox_);
        if(frame==36)io.AddMouseButtonEvent(0,false);
        if(frame==37){require(app.exportAutomaticTail_ && std::abs(app.exportSilenceDb_+84)<1e-9 && std::abs(app.exportSilenceSeconds_-2.25)<1e-9 && app.document_==original,"Reopened tail settings lost values or changed document");std::cout<<"UI automatic tail PASS: mouse toggle, typed threshold/window, close/reopen and document preservation\n";}
        if(frame==39){app.exportEncodingIndex_=1;click(app.exportMasteringBox_);}
        if(frame==40)io.AddMouseButtonEvent(0,false);
        if(frame==42)click(app.exportNormalizationBox_);
        if(frame==43)io.AddMouseButtonEvent(0,false);
        if(frame==44)click(app.exportNormalizationItems_[2]);
        if(frame==45)io.AddMouseButtonEvent(0,false);
        if(frame==46){require(app.exportMastering_.normalization==ExportNormalization::IntegratedLoudness,"LUFS normalization was not selected by mouse");inputAt(app.exportLufsBox_);}
        if(frame==47 || frame==53){io.AddMouseButtonEvent(0,false);io.AddKeyEvent(ImGuiMod_Ctrl,true);io.AddKeyEvent(ImGuiKey_A,true);}
        if(frame==48 || frame==54){io.AddKeyEvent(ImGuiMod_Ctrl,false);io.AddKeyEvent(ImGuiKey_A,false);io.AddInputCharactersUTF8(frame==48?"-23":"-2");}
        if(frame==49 || frame==55)io.AddKeyEvent(ImGuiKey_Enter,true);
        if(frame==50 || frame==56)io.AddKeyEvent(ImGuiKey_Enter,false);
        if(frame==51)require(std::abs(app.exportMastering_.targetLufs+23)<1e-9,"Typed LUFS target failed");
        if(frame==52)inputAt(app.exportPeakCeilingBox_);
        if(frame==57){require(std::abs(app.exportMastering_.targetPeakDbtp+2)<1e-9,"Typed true-peak ceiling failed");click(app.exportDitherBox_);}
        if(frame==58)io.AddMouseButtonEvent(0,false);
        if(frame==59)require(app.exportMastering_.dither==ExportDither::Tpdf && app.document_==original,"Dither toggle failed or export controls changed notes");
        if(frame==60){io.AddMousePosEvent(20,20);io.AddMouseButtonEvent(0,true);}
        if(frame==61)io.AddMouseButtonEvent(0,false);
        if(frame==62){require(!app.exportSettingsOpen_,"Mastering popup did not close");click(app.exportButtonBox_);}
        if(frame==63)io.AddMouseButtonEvent(0,false);
        if(frame==64){require(app.exportSettingsOpen_ && app.exportMastering_.normalization==ExportNormalization::IntegratedLoudness && app.exportMastering_.dither==ExportDither::Tpdf && app.exportMastering_.targetLufs==-23 && app.exportMastering_.targetPeakDbtp==-2 && app.document_==original,"Reopened mastering settings lost values or changed document");std::cout<<"UI MASTERING PASS: mouse LUFS selection, typed target/ceiling, TPDF, reopen and unchanged document\n";}
    }
    static void tempoDemo(AppShell &app) {
        arrangementDemo(app);
        app.seekBeat_ = 4;
    }
    void tempoInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        if (frame == 1) {
            original = app.document_;
            click(app.tempoButtonBox_);
        }
        if (frame == 2)
            io.AddMouseButtonEvent(0, false);
        if (frame == 4) {
            app.tempoEdit_ = 60;
            click(app.tempoAddBox_);
        }
        if (frame == 5)
            io.AddMouseButtonEvent(0, false);
        if (frame == 6) {
            require(app.document_.tempo.size() == 1 && app.document_.tempo[0].at.value() == 4 &&
                        app.document_.tempo[0].bpm == 60,
                    "Tempo UI add failed");
            require(app.document_.patterns == original.patterns, "Tempo UI changed notes");
            app.restoreHistory(false);
            require(app.document_ == original, "Tempo UI undo failed");
            app.restoreHistory(true);
            require(app.document_.tempo.size() == 1, "Tempo UI redo failed");
            std::cout << "UI tempo PASS: cursor tempo point, source preservation, undo/redo\n";
        }
        if(frame==7){
            app.document_.tempo.push_back({newId(),Beat(8),120});
            original=app.document_;
        }
        if(frame==9){require(app.tempoRampBox_[2]>app.tempoRampBox_[0],"Tempo ramp checkbox missing");click(app.tempoRampBox_);}
        if(frame==10)io.AddMouseButtonEvent(0,false);
        if(frame==12){
            require(app.document_.tempo[0].linearToNext,"Tempo ramp mouse toggle failed");
            require(app.document_.patterns==original.patterns,"Tempo ramp altered notes");
            TempoMap map(app.document_);require(std::abs(map.bpmAt(6)-90)<1e-9,"Tempo ramp UI did not change timing");
            auto recorded=app.document_;app.restoreHistory(false);require(app.document_==original,"Tempo ramp undo failed");
            app.restoreHistory(true);require(app.document_==recorded,"Tempo ramp redo failed");
            auto path=app.user_/"tempo-ramp-ui.cwv";saveProject(app.document_,path);require(loadProject(path)==recorded,"Tempo ramp UI save failed");
            original=recorded;
        }
        if(frame==14)click(app.tempoLastRampBox_);
        if(frame==15)io.AddMouseButtonEvent(0,false);
        if(frame==17){require(app.document_==original,"Last tempo point allowed ineffective ramp toggle");
            std::cout<<"UI tempo ramp PASS: mouse toggle, timing, source preservation, undo/redo, save and disabled last point\n";}
    }
    static void partDemo(AppShell &app) {
        arrangementDemo(app);
        app.clipSelection_ = app.document_.clips[0].id;
    }
    void partInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto click = [&](auto box) {
            io.AddMousePosEvent(box[0] + 10, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        };
        if (frame == 1) {
            original = app.document_;
            click(app.partHeaderBox_);
        }
        if (frame == 2)
            io.AddMouseButtonEvent(0, false);
        if (frame == 3)
            click(app.partRepeatBox_);
        if (frame == 4)
            io.AddMouseButtonEvent(0, false);
        if (frame == 5) {
            require(app.document_.clips[0].repeat, "Repeat part UI checkbox failed");
            auto repeats = clipNotes(app.document_.clips[0], app.document_.patterns[0]);
            require(repeats.size() > original.patterns[0].notes.size(),
                    "UI repeat did not create occurrences");
            require(app.document_.patterns == original.patterns, "Loop UI changed source notes");
            app.restoreHistory(false);
            require(app.document_ == original, "Repeat UI undo failed");
            app.restoreHistory(true);
            require(app.document_.clips[0].repeat, "Repeat UI redo failed");
            std::cout
                << "UI part PASS: properties, repeat switch, source preservation, undo/redo\n";
        }
    }
    static void automationDemo(AppShell &app) {
        // App-level transport/transaction integration, driven without a physical audio device.
        app.stop();app.device_.reset();app.headlessAudio_=true;
        app.document_=demoDocument();app.channelIndex_=0;app.seekBeat_=0;app.loop_=false;
        app.document_.channels[0].kind="clap";
        app.document_.channels[0].asset=pathToUtf8(app.base_/"CentweaveTestSynth.clap");
        const auto baseline=app.document_;app.preparedDocument_.reset();app.play();
        app.pluginWriteMode_=0;app.startPluginAutomationTake();
        std::vector<float> sound(24000);app.engine_.process(sound.data(),12000);
        app.capturePluginAutomation(0,PluginEditKind::Begin,0);
        app.capturePluginAutomation(0,PluginEditKind::Value,0,.8);
        app.engine_.process(sound.data(),12000);
        app.capturePluginAutomation(0,PluginEditKind::End,0);
        app.pause();
        require(!app.pluginTake_ && !app.playing_ && app.paused_,"Pause did not finish parameter take");
        require(app.document_.automation.size()==baseline.automation.size()+1,"Touch did not create a curve");
        const auto recorded=app.document_;
        app.recoveryWriter_.flush();require(loadProject(app.user_/"recovery.cwv")==recorded,"Automation recovery missing");
        app.restoreHistory(false);require(app.document_==baseline,"Parameter take not a single undo");
        app.restoreHistory(true);require(app.document_==recorded,"Parameter take redo lost curves");
        app.seekBeat_=1;app.play();app.pluginWriteMode_=1;app.startPluginAutomationTake();
        app.engine_.process(sound.data(),12000);app.finishPluginAutomationTake(false);
        require(app.document_==recorded && !app.pluginTake_,"Discard modified automation");
        app.stop();app.seekBeat_=1;app.play();app.startPluginAutomationTake();
        app.engine_.process(sound.data(),12000);app.stop();
        require(!app.pluginTake_ && app.document_!=recorded,"Write stop lost armed parameters");
        auto written=app.document_;app.restoreHistory(false);require(app.document_==recorded,"Write take undo failed");
        app.restoreHistory(true);require(app.document_==written,"Write take redo failed");
        app.stop();app.seekBeat_=0;app.play();app.pluginWriteMode_=0;app.startPluginAutomationTake();
        app.engine_.process(sound.data(),12000);app.capturePluginAutomation(0,PluginEditKind::Begin,0);
        app.capturePluginAutomation(0,PluginEditKind::Value,0,.3);app.engine_.process(sound.data(),12000);
        const auto beforeTempo=app.document_;app.document_.bpm=60;app.changed(beforeTempo);
        require(!app.pluginTake_ && !app.playing_,"Tempo edit did not close parameter take");
        const auto afterTempoTake=app.document_;
        app.restoreHistory(false);
        require(app.document_.bpm==60 && app.document_.automation==beforeTempo.automation,"Take undo removed the concurrent tempo edit");
        app.restoreHistory(false);require(app.document_==beforeTempo,"Tempo undo order incorrect");
        app.restoreHistory(true);app.restoreHistory(true);require(app.document_==afterTempoTake,"Concurrent edit redo failed");
        const auto &curve=app.document_.automation.front();
        require(std::any_of(curve.points.begin(),curve.points.end(),[](const auto &point){return point.at.value()==1 && std::abs(point.value-.3)<1e-9;}),"Tempo edit changed recorded beat clock");
        app.stop();app.seekBeat_=2;app.pluginWriteMode_=0;app.pluginRecordOutput_=true;app.play();
        auto *module=SDL_LoadObject(pathToUtf8(app.base_/"CentweaveTestSynth.clap").c_str());
        struct ModuleGuard {SDL_SharedObject *module;~ModuleGuard(){if(module)SDL_UnloadObject(module);}} moduleGuard{module};
        require(module,"CLAP output fixture module unavailable");
        auto outputControl=reinterpret_cast<unsigned (*)(unsigned)>(SDL_LoadFunction(module,"cw_test_render"));
        require(outputControl,"CLAP output fixture control unavailable");
        struct ResetOutput {unsigned (*control)(unsigned);~ResetOutput(){control(0);}} outputReset{outputControl};
        app.startPluginAutomationTake();const auto nativeStart=app.engine_.position();const auto nativeBaseline=app.document_;
        outputControl(8192);app.engine_.process(sound.data(),256);outputControl(0);
        app.pluginAutomationTick();app.pause();
        const auto &nativeCurve=app.document_.automation.front();
        const double nativeBeat=TempoMap(nativeBaseline).beatAt(double(nativeStart+16)/48000);
        require(std::any_of(nativeCurve.points.begin(),nativeCurve.points.end(),[&](const auto &point){return std::abs(point.at.value()-nativeBeat)<1e-6 && std::abs(point.value-.8)<1e-12;}),"CLAP output not recorded at actual project sample");
        const auto nativeRecorded=app.document_;app.restoreHistory(false);require(app.document_==nativeBaseline,"Native take undo failed");
        app.restoreHistory(true);require(app.document_==nativeRecorded,"Native take redo failed");
        app.stop();app.seekBeat_=2;app.play();app.startPluginAutomationTake();
        outputControl(8192|16384);app.engine_.process(sound.data(),256);outputControl(0);app.pause();
        require(app.document_==nativeRecorded,"DONT_RECORD changed Touch curves");
        app.stop();app.seekBeat_=2;app.play();app.startPluginAutomationTake();
        outputControl(8192);app.engine_.process(sound.data(),4096);outputControl(0);
        app.pluginAutomationTick();require(app.pluginTake_->failed(),"Event overflow did not invalidate take");app.pause();
        require(app.document_==nativeRecorded,"Incomplete native take committed after overflow");
        app.stop();const auto effectId=newId();app.document_.mixer[0].effects.push_back({effectId,pathToUtf8(app.base_/"CentweaveTestSynth.clap"),{},0,true});
        const auto effectBaseline=app.document_;app.selectEffectAutomation(effectId,0,.5);
        require(app.automationParameter_==4 && app.automationEffectId_==effectId && app.document_.automation.back().channelId==effectId,"Effect curve selection did not bind slot ID");
        const auto effectDoc=app.document_;app.restoreHistory(false);require(app.document_==effectBaseline,"Effect curve creation not one undo");
        app.restoreHistory(true);require(app.document_==effectDoc,"Effect curve redo failed");
        saveProject(effectDoc,app.user_/"effect-automation.cwv");require(loadProject(app.user_/"effect-automation.cwv")==effectDoc,"Effect GUI creation persistence failed");
        app.pluginRecordOutput_=false;app.seekBeat_=0;app.play();app.pluginWriteMode_=0;app.startPluginAutomationTake(0,0);
        const auto effectTakeBaseline=app.document_;
        app.captureEffectAutomation(0,0,PluginEditKind::Begin,0);
        app.captureEffectAutomation(0,0,PluginEditKind::Value,0,.7);
        app.engine_.process(sound.data(),4096);
        app.captureEffectAutomation(0,0,PluginEditKind::End,0);
        app.pause();const auto effectRecorded=app.document_;
        require(effectRecorded!=effectTakeBaseline && !app.pluginTake_,"Effect host Touch did not commit on pause");
        app.restoreHistory(false);require(app.document_==effectTakeBaseline,"Effect Touch undo failed");
        app.restoreHistory(true);require(app.document_==effectRecorded,"Effect Touch redo failed");
        app.play();app.pluginWriteMode_=1;app.startPluginAutomationTake(0,0);
        app.captureEffectAutomation(0,0,PluginEditKind::Value,0,.3);app.engine_.process(sound.data(),4096);
        app.finishPluginAutomationTake(false);require(app.document_==effectRecorded,"Discarded effect Write changed document");app.stop();
        std::cout<<"UI effect host take PASS: Touch pause, undo/redo and Write discard\n";
        app.document_.automation.erase(std::remove_if(app.document_.automation.begin(),app.document_.automation.end(),[&](const auto &lane){return lane.channelId==effectId;}),app.document_.automation.end());
        app.preparedDocument_.reset();
        app.pluginRecordOutput_=true;app.seekBeat_=1;app.play();app.pluginWriteMode_=0;app.startPluginAutomationTake(0,0);
        const auto effectNativeBaseline=app.document_;const auto effectNativeStart=app.engine_.position();
        outputControl(8192);app.engine_.process(sound.data(),256);outputControl(0);app.pluginAutomationTick();app.pause();
        const auto effectLane=std::find_if(app.document_.automation.begin(),app.document_.automation.end(),[&](const auto &lane){return lane.channelId==effectId;});
        require(effectLane!=app.document_.automation.end(),"Effect native take curve missing");
        const auto effectFirstBeat=TempoMap(effectNativeBaseline).beatAt(double(effectNativeStart-app.pluginTakeLatency_)/48000);
        const auto effectNativeBeat=TempoMap(effectNativeBaseline).beatAt(double(effectNativeStart+16-app.pluginTakeLatency_)/48000);
        require(std::any_of(effectLane->points.begin(),effectLane->points.end(),[&](const auto &point){return point.at.value()>=effectFirstBeat-1e-6 && point.at.value()<=effectNativeBeat+1e-6 && std::abs(point.value-.8)<1e-12;}),"Effect output not recorded at project position");
        const auto effectNativeRecorded=app.document_;app.restoreHistory(false);require(app.document_==effectNativeBaseline,"Effect native undo failed");app.restoreHistory(true);require(app.document_==effectNativeRecorded,"Effect native redo failed");
        app.stop();app.seekBeat_=1;app.play();app.startPluginAutomationTake(0,0);
        outputControl(8192|16384);app.engine_.process(sound.data(),256);outputControl(0);app.pause();require(app.document_==effectNativeRecorded,"Effect DONT_RECORD altered curve");
        std::cout<<"UI effect native take PASS: sample position, independent target, undo/redo and DONT_RECORD\n";

        app.stop();const auto eqBaseline=app.document_;
        for(const auto parameter:{EqParameter::Frequency,EqParameter::GainDb,EqParameter::Q})app.selectEqAutomation({0,1,parameter});
        const auto eqRecorded=app.document_;
        require(app.automationParameter_==5 && app.automationEq_.parameter==EqParameter::Q,"EQ target UI selection lost");
        for(const auto parameter:{EqParameter::Frequency,EqParameter::GainDb,EqParameter::Q})require(std::any_of(eqRecorded.automation.begin(),eqRecorded.automation.end(),[&](const auto &lane){return lane.channelId.empty() && lane.parameter==eqAutomationKey({0,1,parameter});}),"EQ UI curve not created");
        for(int i=0;i<3;++i)app.restoreHistory(false);require(app.document_==eqBaseline,"EQ curve undo failed");
        for(int i=0;i<3;++i)app.restoreHistory(true);require(app.document_==eqRecorded,"EQ curve redo failed");
        saveProject(eqRecorded,app.user_/"eq-automation.cwv");require(loadProject(app.user_/"eq-automation.cwv")==eqRecorded,"EQ UI curve persistence failed");
        std::cout<<"UI EQ curves PASS: frequency gain Q targets, undo/redo and persistence\n";
        app.stop();app.document_.mixer[0].eqEnabled=true;app.preparedDocument_.reset();app.seekBeat_=1;app.play();app.pluginWriteMode_=0;app.startEqAutomationTake(0);
        const auto eqTakeBaseline=app.document_;require(app.eqTakeBus_==0 && !app.pluginTakeOutput_,"EQ take armed plugin event source");
        app.captureEqAutomation({0,1,EqParameter::Frequency},PluginEditKind::Begin);
        app.captureEqAutomation({0,1,EqParameter::Frequency},PluginEditKind::Value,1200);
        app.captureEqAutomation({0,1,EqParameter::GainDb},PluginEditKind::Begin);
        app.captureEqAutomation({0,1,EqParameter::GainDb},PluginEditKind::Value,-6);
        app.engine_.process(sound.data(),4096);
        app.captureEqAutomation({0,1,EqParameter::Frequency},PluginEditKind::End);
        app.captureEqAutomation({0,1,EqParameter::GainDb},PluginEditKind::End);
        app.pause();const auto eqTouched=app.document_;require(eqTouched!=eqTakeBaseline && eqTouched.mixer==eqTakeBaseline.mixer && !app.pluginTake_ && app.eqTakeBus_==SIZE_MAX,"EQ Touch failed to commit or changed static controls");
        app.restoreHistory(false);require(app.document_==eqTakeBaseline,"EQ Touch not one undo");app.restoreHistory(true);require(app.document_==eqTouched,"EQ Touch redo failed");
        app.recoveryWriter_.flush();require(loadProject(app.user_/"recovery.cwv")==eqTouched,"EQ Touch recovery missing");
        app.play();app.pluginWriteMode_=1;app.startEqAutomationTake(0);app.captureEqAutomation({0,1,EqParameter::Q},PluginEditKind::Value,1.5);app.engine_.process(sound.data(),4096);app.stop();
        const auto eqWritten=app.document_;require(eqWritten!=eqTouched && eqWritten.mixer==eqTouched.mixer,"EQ Write stop did not commit naturally");
        app.play();app.startEqAutomationTake(0);app.captureEqAutomation({0,1,EqParameter::GainDb},PluginEditKind::Value,-12);app.engine_.process(sound.data(),4096);app.finishPluginAutomationTake(false);require(app.document_==eqWritten && app.eqTakeBus_==SIZE_MAX,"Discarded EQ Write changed project");app.stop();
        std::cout<<"UI EQ take PASS: Touch pause, static controls preserved, undo/redo, recovery, Write stop and discard\n";

        app.automationParameter_=0;app.automationEffectId_.clear();
        std::cout<<"UI effect automation PASS: stable target selection, single undo/redo and persistence\n";
        app.pluginRecordOutput_=false;
        std::cout<<"UI CLAP output take PASS: project sample position, undo/redo, DONT_RECORD and overflow rejection\n";
        std::cout<<"UI parameter take PASS: Touch pause, Write stop, discard, recovery, frozen clock and ordered undo/redo\n";
        app.stop();app.document_=demoDocument();app.preparedDocument_.reset();app.seekBeat_=0;
        arrangementDemo(app);
        app.automationVisible_ = true;
        app.document_.automation = {{newId(),
                                     app.document_.channels[0].id,
                                     "gainDb",
                                     true,
                                     false,
                                     {{newId(), Beat{}, 0}, {newId(), Beat(8), 0}}}};
    }
    void automationInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto box = app.automationBox_;
        float x = box[0] + 2 * app.beatWidth_, y = box[1] + (box[3] - box[1]) / 3;
        if (frame == 1) {
            original = app.document_;
            io.AddMousePosEvent(x, y);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 2)
            io.AddMousePosEvent(x + app.beatWidth_, box[1] + (box[3] - box[1]) / 2);
        if (frame == 3)
            io.AddMouseButtonEvent(0, false);
        if (frame == 4) {
            auto &points = app.document_.automation[0].points;
            require(points.size() == 3 && points[1].at.value() == 3 &&
                        std::abs(points[1].value + 24) < .001,
                    "Automation draw/drag failed");
            app.restoreHistory(false);
            require(app.document_ == original, "Automation drag was not one undo transaction");
            app.restoreHistory(true);
        }
        if (frame == 5) {
            io.AddMousePosEvent(x + app.beatWidth_, box[1] + (box[3] - box[1]) / 2);
            io.AddMouseButtonEvent(1, true);
        }
        if (frame == 6)
            io.AddMouseButtonEvent(1, false);
        if (frame == 7) {
            require(app.document_.automation[0].points.size() == 2,
                    "Automation point delete failed");
            app.restoreHistory(false);
            require(app.document_.automation[0].points.size() == 3,
                    "Automation delete undo failed");
            validate(app.document_);
            std::cout << "UI automation PASS: draw, drag, single undo, redo, delete, delete undo\n";
        }
        if(frame==8) {app.automationParameter_=2;app.automationPoint_.clear();original=app.document_;}
        if(frame==10) {auto b=app.automationCreateBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==11) io.AddMouseButtonEvent(0,false);
        if(frame==13) {
            require(app.document_.automation.size()==2 && app.document_.automation.back().channelId.empty(),"Master curve create failed");
            app.restoreHistory(false);require(app.document_==original,"Master create undo failed");app.restoreHistory(true);
            auto path=app.user_/"master-automation.cwv";saveProject(app.document_,path);require(loadProject(path)==app.document_,"Master GUI persistence failed");
            std::cout<<"UI Master automation PASS: create, undo/redo and persistence\n";
        }
        if(frame==14) {app.seekBeat_=4;app.document_.automation.back().points.front().value=0;app.document_.automation.back().points.back().value=-24;}
        if(frame==16) {
            require(std::abs(app.automationPreview_+12)<1e-9,"Master cursor preview incorrect");original=app.document_;
            auto b=app.automationReadBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);
        }
        if(frame==17) io.AddMouseButtonEvent(0,false);
        if(frame==19) {
            require(!app.document_.automation.back().enabled,"Master reading toggle failed");
            require(std::abs(app.automationPreview_-20*std::log10(app.document_.masterGain))<1e-9,"Disabled preview not static gain");
            app.restoreHistory(false);require(app.document_==original,"Read toggle undo failed");app.restoreHistory(true);
            std::cout<<"UI automation readout PASS: cursor value, disabled fallback and undo/redo\n";
        }
        if(frame==21) {original=app.document_;auto b=app.automationCopyBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==22 || frame==27 || frame==33) io.AddMouseButtonEvent(0,false);
        if(frame==24) {require(app.document_==original && app.automationClipboard_.has_value(),"Copy changed document or missed curve");app.channelIndex_=1;app.automationParameter_=0;}
        if(frame==26) {auto b=app.automationPasteBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==29) {
            require(app.document_.automation.size()==3,"Paste did not create target curve");auto &source=app.document_.automation[1];auto &copy=app.document_.automation[2];
            require(copy.channelId==app.document_.channels[1].id && copy.points[1].value==-24 && copy.points[0].id!=source.points[0].id,"Pasted curve target or independence incorrect");
            app.restoreHistory(false);require(app.document_==original,"Paste undo failed");app.restoreHistory(true);
            auto path=app.user_/"copied-curves.cwv";saveProject(app.document_,path);require(loadProject(path)==app.document_,"Pasted curve save failed");
            original=app.document_;app.automationParameter_=1;
        }
        if(frame==32) {auto b=app.automationPasteBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==35) {require(app.document_==original,"Incompatible paste changed document");std::cout<<"UI curve clipboard PASS: copy, target paste, independent IDs, undo/redo, save and mismatch blocking\n";app.automationParameter_=0;}
        if(frame==37) {original=app.document_;auto b=app.automationPasteCursorBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==38) io.AddMouseButtonEvent(0,false);
        if(frame==40) {
            require(app.document_.automation.back().points.front().at==Beat(4) && app.document_.automation.back().points.back().at==Beat(12),"Cursor paste GUI alignment failed");
            app.restoreHistory(false);require(app.document_==original,"Cursor paste undo failed");app.restoreHistory(true);
            auto path=app.user_/"offset-curves.cwv";saveProject(app.document_,path);require(loadProject(path)==app.document_,"Cursor paste GUI save failed");
            std::cout<<"UI cursor paste PASS: first point alignment, relative spacing, undo/redo and save\n";
        }
        if(frame==43) {original=app.document_;auto b=app.automationTransformBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==44 || frame==49 || frame==54 || frame==59 || frame==62) io.AddMouseButtonEvent(0,false);
        if(frame==46) {app.automationTransformStart_=6;app.automationTransformNumerator_=1;app.automationTransformDenominator_=2;require(app.document_==original,"Transform preview modified document");}
        if(frame==48) {auto b=app.automationTransformApplyBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==51) {
            auto &points=app.document_.automation.back().points;
            require(points.front().at==Beat(6) && points.back().at==Beat(10) && points.front().id==original.automation.back().points.front().id,"Transform GUI timing or identity failed");
            app.restoreHistory(false);require(app.document_==original,"Transform undo failed");app.restoreHistory(true);
            auto path=app.user_/"transformed-curve.cwv";saveProject(app.document_,path);require(loadProject(path)==app.document_,"Transform GUI save failed");original=app.document_;
        }
        if(frame==53) {auto b=app.automationTransformBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==56) app.automationTransformStart_=-1;
        if(frame==58) {auto b=app.automationTransformApplyBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==61) {require(app.document_==original,"Invalid transform modified document");auto b=app.automationTransformCancelBox_;io.AddMousePosEvent((b[0]+b[2])/2,(b[1]+b[3])/2);io.AddMouseButtonEvent(0,true);}
        if(frame==64) {require(app.document_==original,"Transform cancel modified document");std::cout<<"UI transform PASS: preview, move/scale, stable IDs, undo/redo, save and invalid/cancel\n";}
        auto clickEq=[&](const auto &box){require(box[2]>box[0] && box[3]>box[1],"EQ control box missing");io.AddMousePosEvent((box[0]+box[2])/2,(box[1]+box[3])/2);io.AddMouseButtonEvent(0,true);};
        if(frame==65){app.stop();app.document_=demoDocument();app.document_.mixer[0].eqEnabled=true;app.preparedDocument_.reset();app.seekBeat_=0;app.mixerVisible_=true;app.mixerSelection_=0;app.mixerHeight_=550;app.pluginWriteMode_=0;original=app.document_;app.play();}
        if(frame==68)clickEq(app.eqRecordBox_);
        if(frame==69 || frame==74 || frame==78 || frame==80)io.AddMouseButtonEvent(0,false);
        if(frame==71){require(app.pluginTake_ && app.eqTakeBus_==0,"EQ record button did not start take");clickEq(app.eqGainBoxes_[0]);}
        if(frame==72 || frame==73){const auto box=app.eqGainBoxes_[0];io.AddMousePosEvent((box[0]+box[2])/2+(frame==72?40:60),(box[1]+box[3])/2);std::array<float,8192> audio{};app.engine_.process(audio.data(),4096);}
        if(frame==75){
            require(app.pluginTake_ && app.document_==original && !app.mixBefore_,"EQ mouse drag changed static mixer or stopped recording");
            require(std::abs(app.eqTakeValues_[1])>.01,"EQ mouse drag did not change take value");app.pause();
            const auto recorded=app.document_;const auto target=eqAutomationKey({0,0,EqParameter::GainDb});require(std::any_of(recorded.automation.begin(),recorded.automation.end(),[&](const auto &lane){return lane.parameter==target && std::any_of(lane.points.begin(),lane.points.end(),[](const auto &point){return std::abs(point.value)>.01;});}),"EQ mouse gesture not recorded");
            app.restoreHistory(false);require(app.document_==original,"EQ mouse take undo failed");app.restoreHistory(true);require(app.document_==recorded,"EQ mouse take redo failed");original=recorded;app.stop();app.play();
        }
        if(frame==77)clickEq(app.eqRecordBox_);
        if(frame==79){require(app.pluginTake_ && app.eqTakeBus_==0,"Second EQ take not started by mouse");clickEq(app.eqDiscardBox_);}
        if(frame==82){require(!app.pluginTake_ && app.document_==original && app.eqTakeBus_==SIZE_MAX,"EQ discard button altered document or left take active");app.stop();std::cout<<"UI EQ mouse PASS: record button, gain drag/release, unchanged static controls, one undo/redo and discard button\n";}

        if(frame==84){
            app.stop();app.mixerVisible_=false;app.automationVisible_=false;app.browserTab_=0;
            app.document_=demoDocument();app.channelIndex_=0;
            auto &channel=app.document_.channels[0];channel.kind="clap";channel.asset=pathToUtf8(app.base_/"CentweaveTestSynth.clap");
            app.ensurePluginPreview();routingModule=SDL_LoadObject(channel.asset.c_str());require(routingModule,"Routing module missing");
            routingControl=reinterpret_cast<unsigned (*)(unsigned)>(SDL_LoadFunction(routingModule,"cw_test_render"));require(routingControl,"Routing control missing");
            app.stop();routingControl(262144);app.preparedDocument_.reset();original=app.document_;
        }
        if(frame==87)clickEq(app.pluginSeparateBox_);
        if(frame==88 || frame==92 || frame==95 || frame==101 || frame==104 || frame==110)io.AddMouseButtonEvent(0,false);
        if(frame==90){require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>({1,1}),"Output enable mouse failed");}
        if(frame==91)clickEq(app.pluginRouteBoxes_[1]);
        if(frame==94)clickEq(app.pluginDestinationBoxes_[3]);
        if(frame==97){
            require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>({1,2}),"Output destination mouse failed");
            const auto routed=app.document_;app.restoreHistory(false);require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>({1,1}),"Route undo failed");app.restoreHistory(true);require(app.document_==routed,"Route redo failed");
            const auto path=app.user_/"output-routing.cwv";saveProject(routed,path);require(loadProject(path)==routed,"Route GUI save failed");
        }
        if(frame==100)clickEq(app.pluginRouteBoxes_[1]);
        if(frame==103)clickEq(app.pluginDestinationBoxes_[0]);
        if(frame==106)require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>({1,-1}),"Disable output mouse failed");
        if(frame==109)clickEq(app.pluginSeparateBox_);
        if(frame==112){require(app.document_.channels[0].pluginOutputRoutes.empty(),"Merged mode mouse failed");app.restoreHistory(false);require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>({1,-1}),"Merged mode undo failed");app.stop();std::cout<<"UI output routing PASS: enable, destination, disable bus, merge, undo/redo and save\n";}

        if(frame==114){auto &c=app.document_.channels[0];c.pluginOutputIds={100,999};c.pluginOutputRoutes={1,2};app.preparedDocument_.reset();original=app.document_;}
        if(frame==117)clickEq(app.pluginRefreshOutputsBox_);
        if(frame==118)io.AddMouseButtonEvent(0,false);
        if(frame==121){
            auto &c=app.document_.channels[0];require(c.pluginOutputIds==std::vector<std::uint32_t>({100,999,101}) && c.pluginOutputRoutes==std::vector<int>({1,2,-1}),"Refresh output ports mouse failed");
            const auto refreshed=app.document_;app.restoreHistory(false);require(app.document_==original,"Refresh routes undo failed");app.restoreHistory(true);require(app.document_==refreshed,"Refresh routes redo failed");
            const auto path=app.user_/"refreshed-output.cwv";saveProject(refreshed,path);require(loadProject(path)==refreshed,"Refreshed routes persistence failed");
            app.stop();original=refreshed;std::cout<<"UI output refresh PASS: retained missing ports, silent new ports, undo/redo and save\n";
        }

        if(frame==124)clickEq(app.pluginPruneOutputsBox_);
        if(frame==125)io.AddMouseButtonEvent(0,false);
        if(frame==128){
            const auto &c=app.document_.channels[0];require(c.pluginOutputIds==std::vector<std::uint32_t>({100,101}) && c.pluginOutputRoutes==std::vector<int>({1,-1}),"Cleanup missing routes mouse failed");
            const auto cleaned=app.document_;app.restoreHistory(false);require(app.document_==original,"Cleanup undo lost missing route");app.restoreHistory(true);require(app.document_==cleaned,"Cleanup redo failed");
            const auto path=app.user_/"cleaned-output.cwv";saveProject(cleaned,path);require(loadProject(path)==cleaned,"Cleaned routes persistence failed");
            app.stop();routingControl(0);SDL_UnloadObject(routingModule);routingModule=nullptr;std::cout<<"UI output cleanup PASS: surviving destinations, undo/redo and save\n";
        }

    }
    static void arrangementDemo(AppShell &app) {
        app.playlistVisible_ = true;
        app.document_ = demoDocument();
        app.document_.clips[0].length = Beat(8);
        Channel channel;
        channel.id = newId();
        channel.name = "RasterTone";
        channel.kind = "raster";
        channel.asset.clear();
        channel.mixer = 2;
        app.document_.channels.push_back(channel);
        auto pattern = app.document_.patterns[0];
        pattern.id = newId();
        pattern.name = "Raster melody";
        for (auto &note : pattern.notes) {
            note.id = newId();
            note.channelId = channel.id;
            note.pitch.value *= 2;
        }
        app.document_.patterns.push_back(pattern);
        app.document_.clips.push_back({newId(), pattern.id, Beat(8), Beat(8), 1, false});
        app.document_.clips.push_back(
            {newId(), app.document_.patterns[0].id, Beat(8), Beat(8), 0, false});
        app.document_.mixer[1].eqEnabled = true;
        app.document_.mixer[1].eq[1].gainDb = 3;
        app.mixerSelection_ = 1;
        app.beatWidth_ = 52;
    }
    void arrangementInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto box = app.rollDropBox_;
        auto point = ImVec2(box[0] + app.beatWidth_, box[1] + 25);
        if (frame == 1) {
            original = app.document_;
            io.AddMousePosEvent(point.x, point.y);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 2)
            io.AddMousePosEvent(point.x + 2 * app.beatWidth_, point.y + 58);
        if (frame == 3)
            io.AddMouseButtonEvent(0, false);
        if (frame == 4) {
            require(app.document_.clips[0].start.value() == 2 && app.document_.clips[0].row == 1,
                    "Playlist clip drag did not move beat and row");
            require(app.document_.clips[0].channelId == app.document_.channels[1].id,
                    "Moved part did not bind destination instrument");
            require(app.document_.clips[0].patternId != app.document_.clips[2].patternId,
                    "Moving shared part modified another instance");
            io.AddMousePosEvent(box[0] + 5 * app.beatWidth_, box[1] - 12);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 5)
            io.AddMouseButtonEvent(0, false);
        if (frame == 6) {
            require(app.seekBeat_ == 5, "Playlist ruler seek failed");
            app.restoreHistory(false);
            require(app.document_ == original, "Playlist undo lost notes or clips");
        }
        if (frame == 7) {
            io.AddMousePosEvent(box[0] + 4 * app.beatWidth_, box[1] + 83);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 8)
            io.AddMouseButtonEvent(0, false);
        if (frame == 9) {
            auto &part = app.document_.clips.back();
            require(part.channelId == app.document_.channels[1].id,
                    "New part ignored selected track");
            auto pattern =
                std::find_if(app.document_.patterns.begin(), app.document_.patterns.end(),
                             [&](auto &p) { return p.id == part.patternId; });
            require(pattern != app.document_.patterns.end() && pattern->notes.empty(),
                    "New note part reused global pattern");
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddMousePosEvent(box[0] + 4.5f * app.beatWidth_, box[1] + 83);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 10)
            io.AddMousePosEvent(box[0] + 5.5f * app.beatWidth_, box[1] + 83);
        if (frame == 11) {
            io.AddMouseButtonEvent(0, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
        }
        if (frame == 12) {
            auto count = app.document_.clips.size();
            require(count == original.clips.size() + 2, "Part copy not created");
            require(app.document_.clips[count - 1].patternId !=
                        app.document_.clips[count - 2].patternId,
                    "Copied parts share editable notes");
            validate(app.document_);
        }
    }
    void rollEditInput(AppShell &app, int frame) {
        auto &io = ImGui::GetIO();
        auto box = app.keyboardBox_;
        float gridX = box[2], gridY = box[1], height = box[3] - box[1];
        auto point =
            ImVec2(gridX + 2 * app.beatWidth_ + 10,
                   gridY + (app.highMidi_ - 64.5f) / (app.highMidi_ - app.lowMidi_) * height);
        if (frame == 1) {
            original = app.document_;
            io.AddMousePosEvent(gridX + 600, gridY + 80);
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
        }
        if (frame == 2) {
            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
        }
        if (frame == 3) {
            require(app.noteSelection_.size() == 6, "Roll select all failed");
            io.AddMousePosEvent(point.x, point.y);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 4)
            io.AddMousePosEvent(point.x + app.beatWidth_, point.y);
        if (frame == 5)
            io.AddMouseButtonEvent(0, false);
        if (frame == 6) {
            for (std::size_t i = 0; i < 6; ++i)
                require(app.document_.patterns[0].notes[i].start.value() ==
                            original.patterns[0].notes[i].start.value() + 1,
                        "Roll group drag did not preserve relative time");
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_C, true);
        }
        if (frame == 7) {
            io.AddKeyEvent(ImGuiKey_C, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
        }
        if (frame == 8) {
            io.AddMousePosEvent(gridX + 7 * app.beatWidth_, gridY + 90);
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_V, true);
        }
        if (frame == 9) {
            io.AddKeyEvent(ImGuiKey_V, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
        }
        if (frame == 10) {
            require(app.document_.patterns[0].notes.size() == 12, "Roll paste failed");
            validate(app.document_);
            app.restoreHistory(false);
            require(app.document_.patterns[0].notes.size() == 6, "Roll paste undo failed");
            app.restoreHistory(false);
            require(app.document_ == original, "Roll group transaction undo failed");
        }
    }
    Document original;
    double span = 0, anchor = 0;
    std::uint64_t pausedPosition = 0;
    ImVec2 keyPoint{}, assetPoint{}, dropPoint{};
    static void require(bool ok, const char *message) {
        if (!ok)
            throw std::runtime_error(message);
    }
    void input(AppShell &app, int frame, const std::filesystem::path &asset) {
        auto &io = ImGui::GetIO();
        if (frame == 1) {
            original = app.document_;
            auto box = app.keyboardBox_;
            require(box[2] > box[0], "Keyboard geometry missing");
            keyPoint =
                ImVec2((box[0] + box[2]) / 2,
                       box[1] + float((app.highMidi_ - 69) / (app.highMidi_ - app.lowMidi_)) *
                                    (box[3] - box[1]));
            io.AddMousePosEvent(keyPoint.x, keyPoint.y);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 7)
            io.AddMouseButtonEvent(0, false);
        if (frame == 9) {
            span = app.highMidi_ - app.lowMidi_;
            keyPoint = io.MousePos;
            auto box = app.keyboardBox_;
            anchor = app.highMidi_ - (keyPoint.y - box[1]) / (box[3] - box[1]) * span;
            io.AddKeyEvent(ImGuiMod_Alt, true);
            io.AddMouseWheelEvent(0, 2);
        }
        if (frame == 10)
            io.AddKeyEvent(ImGuiMod_Alt, false);
        if (frame == 11 || frame == 15 || frame == 18)
            io.AddKeyEvent(ImGuiKey_Space, true);
        if (frame == 12 || frame == 16 || frame == 19)
            io.AddKeyEvent(ImGuiKey_Space, false);
        if (frame == 20) {
            auto before = app.document_;
            auto note = app.document_.patterns[0].notes[0];
            note.id = newId();
            note.start = Beat{6};
            app.document_.patterns[0].notes.push_back(note);
            app.changed(before);
            require(app.playing_, "Future note edit stopped GUI transport");
        }
        if (frame == 21) {
            settlePlaybackCompilation(app);
            require(app.playing_ && !app.engine_.takePlanRejection(), "GUI plan swap failed");
            std::array<float, 512> block{};
            app.restoreHistory(false);
            require(app.playing_ && app.document_.patterns == original.patterns,
                    "Future edit undo stopped playback or changed original notes");
            app.engine_.process(block.data(), 256);settlePlaybackCompilation(app);
            app.restoreHistory(true);
            require(app.playing_ && app.document_.patterns[0].notes.size() ==
                                        original.patterns[0].notes.size() + 1,
                    "Live redo failed");
            app.engine_.process(block.data(), 256);settlePlaybackCompilation(app);
            app.restoreHistory(false);
            require(app.playing_ && app.document_.patterns == original.patterns,
                    "Second live undo failed");
            app.engine_.process(block.data(), 256);settlePlaybackCompilation(app);
            app.engine_.process(block.data(),256);
            app.pause();
            app.browserDirectory_ = asset.parent_path();
            app.refreshBrowser();
            app.browserTab_ = 1;
            app.autoPreview_ = false;
        }
        if (frame == 23) {
            auto found = std::find_if(app.browserBoxes_.begin(), app.browserBoxes_.end(),
                                      [&](auto &entry) { return entry.first == asset; });
            require(found != app.browserBoxes_.end(), "Test WAV not visible in browser");
            auto box = found->second;
            assetPoint = ImVec2((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            auto roll = app.rollDropBox_;
            dropPoint = ImVec2(roll[0] + 120, roll[1] + 90);
        }
        if (frame == 24) {
            io.AddMousePosEvent(assetPoint.x, assetPoint.y);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 25)
            io.AddMousePosEvent(assetPoint.x + 12, assetPoint.y);
        if (frame == 26)
            io.AddMousePosEvent(dropPoint.x, dropPoint.y);
        if (frame == 27)
            io.AddMouseButtonEvent(0, false);
        if (frame == 30) {
            auto box = app.masterDbBox_;
            io.AddMousePosEvent((box[0] + box[2]) / 2, (box[1] + box[3]) / 2);
            io.AddMouseButtonEvent(0, true);
        }
        if (frame == 31) {
            io.AddMouseButtonEvent(0, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
        }
        if (frame == 32) {
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddInputCharactersUTF8("-6");
        }
        if (frame == 33)
            io.AddKeyEvent(ImGuiKey_Enter, true);
        if (frame == 34)
            io.AddKeyEvent(ImGuiKey_Enter, false);
        if(frame==36){
            app.stop();auto channel=app.document_.channels.front();channel.id=newId();channel.name="Delete target";
            app.document_.channels.push_back(channel);app.channelIndex_=app.document_.channels.size()-1;app.browserTab_=0;
            auto note=app.document_.patterns.front().notes.front();note.id=newId();note.channelId=channel.id;
            app.document_.patterns.front().notes.push_back(note);
            original=app.document_;
        }
        if(frame==38){const auto box=app.deleteTrackButtonBox_;require(box[2]>box[0],"Delete track button geometry missing");io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);io.AddMouseButtonEvent(0,true);}
        if(frame==39)io.AddMouseButtonEvent(0,false);
        if(frame==44){app.stop();auto &note=app.document_.patterns.front().notes.front();note.duration=Beat(2);note.brightnessCurve.clear();app.selected_=note.id;app.expressionEditorOpen_=true;app.expressionType_=2;app.expressionPoint_=-1;original=app.document_;}
        auto point=[&](double beat,double value){const auto box=app.expressionCanvasBox_;require(box[2]>box[0],"Expression canvas missing");return ImVec2(box[0]+float(beat/2)*(box[2]-box[0]),box[3]-float(value)*(box[3]-box[1]));};
        if(frame==46){const auto p=point(.5,.75);io.AddMousePosEvent(p.x,p.y);io.AddMouseButtonEvent(0,true);}
        if(frame==47){const auto p=point(1,.25);io.AddMousePosEvent(p.x,p.y);}
        if(frame==48)io.AddMouseButtonEvent(0,false);
        if(frame==52){app.selected_=app.document_.patterns.front().notes.front().id;app.expressionPoint_=0;app.expressionBeat_=.75;app.expressionValue_=.6;}
        if(frame==53){const auto box=app.expressionApplyBox_;io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);io.AddMouseButtonEvent(0,true);}
        if(frame==54)io.AddMouseButtonEvent(0,false);
        if(frame==58)app.expressionScale_=2;
        if(frame==59){const auto box=app.expressionScaleBox_;io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);io.AddMouseButtonEvent(0,true);}
        if(frame==60)io.AddMouseButtonEvent(0,false);
        if(frame==65){const auto p=point(1.5,.6);io.AddMousePosEvent(p.x,p.y);io.AddMouseButtonEvent(1,true);}
        if(frame==66)io.AddMouseButtonEvent(1,false);
        if(frame==89){original=app.document_;app.spectrumOpen_=true;app.spectralGainDb_=0;app.startSpectralRender(app.user_/("spectral-render-"+newId()+".wav"));}
        if(frame==90 && app.spectralRenderFuture_.valid())app.spectralRenderFuture_.wait();
        if(frame==92){const auto box=app.spectralAudioImportBox_;require(box[2]>box[0],"Resynthesis import geometry missing");io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);}
        if(frame==93)io.AddMouseButtonEvent(0,true);
        if(frame==94)io.AddMouseButtonEvent(0,false);
        if(frame==97){const auto box=app.spectralHeaderBox_;io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);}
        if(frame==98)io.AddMouseButtonEvent(0,true);
        if(frame==99)io.AddMouseButtonEvent(0,false);
        auto regionClick=[&](const auto &box){require(box[2]>box[0],"Region button missing");io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);io.AddMouseButtonEvent(0,true);};
        if(frame==104){const auto box=app.spectrumHeatmapBox_;io.AddKeyEvent(ImGuiMod_Shift,true);io.AddMousePosEvent(box[0]+.2f*(box[2]-box[0]),box[1]+.3f*(box[3]-box[1]));io.AddMouseButtonEvent(0,true);}
        if(frame==105){const auto box=app.spectrumHeatmapBox_;io.AddMousePosEvent(box[0]+.7f*(box[2]-box[0]),box[1]+.7f*(box[3]-box[1]));}
        if(frame==106){io.AddMouseButtonEvent(0,false);io.AddKeyEvent(ImGuiMod_Shift,false);}
        if(frame==109)regionClick(app.spectralRegionAddBox_);
        if(frame==110)io.AddMouseButtonEvent(0,false);
        if(frame==112){app.spectralRegionDraft_.gainDb=-6;regionClick(app.spectralRegionApplyBox_);}
        if(frame==113)io.AddMouseButtonEvent(0,false);
        if(frame==115)regionClick(app.spectralRegionUndoBox_);
        if(frame==116)io.AddMouseButtonEvent(0,false);
        if(frame==118)regionClick(app.spectralRegionRedoBox_);
        if(frame==119)io.AddMouseButtonEvent(0,false);
        if(frame==121){app.spectralRegionIndex_=0;regionClick(app.spectralRegionDeleteBox_);}
        if(frame==122)io.AddMouseButtonEvent(0,false);
        if(frame==124){app.spectralRegionDraft_.startSeconds=.2;app.spectralRegionDraft_.endSeconds=.7;app.spectralRegionDraft_.lowerHz=200;app.spectralRegionDraft_.upperHz=1000;app.spectralRegionDraft_.gainDb=-12;regionClick(app.spectralRegionAddBox_);}
        if(frame==125)io.AddMouseButtonEvent(0,false);
        if(frame==127)app.startSpectralRender(app.user_/("spectral-mask-"+newId()+".wav"));
        if(frame==128 && app.spectralRenderFuture_.valid())app.spectralRenderFuture_.wait();
        if(frame==131){app.stop();app.document_=demoDocument();app.channelIndex_=0;app.useAsset(asset,0);app.browserTab_=0;original=app.document_;}
        if(frame==134)regionClick(app.instrumentSettingsBox_);
        if(frame==135)io.AddMouseButtonEvent(0,false);
        if(frame==136){io.AddMousePosEvent(120,520);io.AddMouseWheelEvent(0,-3);}
        if(frame==138)regionClick(app.samplerQualityBox_);
        if(frame==139)io.AddMouseButtonEvent(0,false);
        if(frame==141)regionClick(app.samplerSincOptionBox_);
        if(frame==142)io.AddMouseButtonEvent(0,false);
        if(frame==149){app.stop();app.mixerSelection_=0;app.builtinEffectsOpen_=true;original=app.document_;}
        if(frame==151)regionClick(app.reverbEnableBox_);
        if(frame==152)io.AddMouseButtonEvent(0,false);
        if(frame==156)regionClick(app.limiterEnableBox_);
        if(frame==157)io.AddMouseButtonEvent(0,false);
        if(frame==162)regionClick(app.builtinLookaheadBox_);
        if(frame==163){io.AddMouseButtonEvent(0,false);io.AddKeyEvent(ImGuiMod_Ctrl,true);io.AddKeyEvent(ImGuiKey_A,true);}
        if(frame==164){io.AddKeyEvent(ImGuiMod_Ctrl,false);io.AddKeyEvent(ImGuiKey_A,false);io.AddInputCharactersUTF8("10");}
        if(frame==165)io.AddKeyEvent(ImGuiKey_Enter,true);
        if(frame==166)io.AddKeyEvent(ImGuiKey_Enter,false);
        if(frame==175){app.stop();auto second=app.document_.channels[0];second.id=newId();app.document_.channels.push_back(second);for(auto &channel:app.document_.channels)channel.asset="missing/relink-fixture.wav";original=app.document_;app.history_=History{};app.refreshResources(true);}
        if(frame==176 && app.resourceFuture_.valid())app.resourceFuture_.wait();
        if(frame==178){require(app.resourceOpen_ && app.resourceRows_.size()==2,"Missing-resource audit did not open repair panel");for(const auto &r:app.resourceRows_)require(r.status==ResourceStatus::Missing,"Missing-resource row incorrect");const auto replacement=pathToUtf8(std::filesystem::absolute(asset));std::snprintf(app.resourceReplacement_.data(),app.resourceReplacement_.size(),"%s",replacement.c_str());}
        if(frame==180)regionClick(app.resourceValidateBox_);
        if(frame==181)io.AddMouseButtonEvent(0,false);
        if(frame==182 && app.resourceFuture_.valid())app.resourceFuture_.wait();
        if(frame==184){require(app.resourcePlans_.size()==2,"Resource validation did not produce both uses");regionClick(app.resourceApplyBox_);}
        if(frame==185)io.AddMouseButtonEvent(0,false);
        if(frame==186 && app.resourceFuture_.valid())app.resourceFuture_.wait();
        if(frame==196){
            app.stop();app.resourceOpen_=false;app.document_=Document{};app.preparedDocument_.reset();app.history_=History{};
            const auto longFile=std::filesystem::absolute(asset.parent_path().parent_path()/"long-stream.wav");
            app.importAudioClip(longFile,0,0);app.playlistVisible_=true;app.browserTab_=0;
            require(app.document_.channels.size()==2 && app.document_.channels[1].kind=="sampler","Long audio import failed");
            const auto info=SampleAsset::inspect(longFile);require(std::uint64_t(std::llround(TempoMap(app.document_).secondsAt(app.document_.clips.back().length.value())*48000))==info.frames,"Long clip duration lost source frames");
            original=app.document_;app.restoreHistory(false);require(app.document_.channels.size()==1,"Long import undo failed");app.restoreHistory(true);require(app.document_==original,"Long import redo failed");
            app.channelIndex_=1;app.startWaveform();app.seekBeat_=1250;app.play();
            require(app.playing_ && app.engine_.instrument(1)->usesStreaming(),"GUI did not use streaming playback");
            std::vector<float> rendered(8192);app.engine_.process(rendered.data(),4096);require(!app.engine_.takePluginProcessingError(),"GUI distant seek stream error");
            require(std::any_of(rendered.begin(),rendered.end(),[](float x){return std::abs(x)>1e-5;}),"GUI distant seek silent");app.stop();
            app.pluginFailure_=true;app.status_="Foreground streaming failure"; // A background waveform must not replace an active fault message.
        }
        if(frame==197 && app.waveformFuture_.valid())app.waveformFuture_.wait();




        if(frame==69){original=app.document_;app.spectrumOpen_=true;app.spectrumPath_=asset;app.spectrumSettings_.fftSize=32768;app.spectrumSettings_.hop=8192;app.spectrumSettings_.thresholdDb=-30;app.startSpectrumAnalysis();}
        if(frame==70 && app.spectrumFuture_.valid())app.spectrumFuture_.wait(); // Test only: ensure worker completion before exercising tabs.
        if(frame==72){const auto box=app.spectrumHeatmapTabBox_;require(box[2]>box[0],"Heatmap tab missing");io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);}
        if(frame==73)io.AddMouseButtonEvent(0,true);
        if(frame==74)io.AddMouseButtonEvent(0,false);
        if(frame==71)app.spectrumFrame_=1000000;
        if(frame==75){const auto box=app.spectrumHeatmapBox_;require(box[2]>box[0],"Heatmap canvas missing");io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);io.AddMouseButtonEvent(0,true);}
        if(frame==76)io.AddMouseButtonEvent(0,false);
        if(frame==78){const auto box=app.spectrumImportBox_;require(box[2]>box[0],"Spectrum import button missing");io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);io.AddMouseButtonEvent(0,true);}
        if(frame==79)io.AddMouseButtonEvent(0,false);
        if(frame==83){const auto box=app.spectrumTrackImportBox_;require(box[2]>box[0],"Tracked import button missing");io.AddMousePosEvent((box[0]+box[2])*.5f,(box[1]+box[3])*.5f);}
        if(frame==84)io.AddMouseButtonEvent(0,true);
        if(frame==85)io.AddMouseButtonEvent(0,false);
    }
    void output(AppShell &app, int frame, const std::filesystem::path &asset) {
        std::array<float, 512> audio{};
        if (app.playing_)
            app.engine_.process(audio.data(), 256);
        if (app.auditioning_)
            app.auditionEngine_.process(audio.data(), 256);
        if (frame == 3) {
            require(app.activeKey_ == 69, "Piano key did not react to click");
            require(app.auditionEngine_.peak() > 1e-5, "Piano key produced no internal audio");
            require(app.document_ == original, "Keyboard audition modified project");
        }
        if (frame == 7)
            require(app.keyboardId_ == 0 && app.activeKey_ == -1, "Keyboard release failed");
        if (frame == 9) {
            require(app.highMidi_ - app.lowMidi_ < span, "Alt wheel did not zoom vertically");
            auto box = app.keyboardBox_;
            auto ratio = (keyPoint.y - box[1]) / (box[3] - box[1]);
            auto current = app.highMidi_ - ratio * (app.highMidi_ - app.lowMidi_);
            if (std::abs(current - anchor) >= .001)
                throw std::runtime_error(
                    "Vertical zoom moved cursor pitch: " + std::to_string(current) + " expected " +
                    std::to_string(anchor) + " mouse=" + std::to_string(keyPoint.y) +
                    " top=" + std::to_string(box[1]) + " bottom=" + std::to_string(box[3]));
        }
        if (frame == 11)
            require(app.playing_ && app.engine_.position() > 0, "Space did not start playback");
        if (frame == 15) {
            require(!app.playing_ && !app.paused_, "Space did not stop");
            pausedPosition = app.engine_.position();
        }
        if (frame == 17)
            require(app.engine_.position() == pausedPosition, "Paused transport advanced");
        if (frame == 18)
            require(app.playing_ && app.engine_.position() == pausedPosition + 256,
                    "Space restarted from wrong position");
        if (frame == 28) {
            require(app.document_.channels[0].kind == "sampler" &&
                        pathFromUtf8(app.document_.channels[0].asset) == asset,
                    "Browser drag did not replace selected instrument");
            require(app.document_.patterns == original.patterns, "Browser drag modified notes");
        }
        if (frame == 35)
            require(std::abs(app.document_.masterGain - std::pow(10., -6. / 20)) < 1e-6,
                    "Mixer dB text input did not update linear gain");
        if(frame==41){
            require(app.document_.channels.size()+1==original.channels.size(),"Delete track button did not remove channel");
            require(app.document_.patterns.front().notes.size()+1==original.patterns.front().notes.size(),"Delete track button left notes");
            require(app.channelIndex_<app.document_.channels.size() && !app.playing_,"Delete track left invalid selection/playback");
            app.restoreHistory(false);require(app.document_==original,"Delete track mouse undo lost project");
            app.restoreHistory(true);require(app.document_.channels.size()+1==original.channels.size(),"Delete track mouse redo failed");
            std::cout<<"UI TRACK DELETE PASS: mouse click, owned notes, valid selection, undo/redo\n";
        }
        if(frame==50){const auto &curve=app.document_.patterns.front().notes.front().brightnessCurve;
            require(curve.size()==1 && std::abs(curve[0].at.value()-1)<1e-5 && std::abs(curve[0].value-.25)<1e-5,"Expression mouse drag failed");
            const auto edited=app.document_;app.restoreHistory(false);require(app.document_==original,"Expression drag not one undo");app.restoreHistory(true);require(app.document_==edited,"Expression drag redo lost data");}
        if(frame==56){const auto &curve=app.document_.patterns.front().notes.front().brightnessCurve;require(curve.size()==1 && curve[0].at==Beat(3,4) && curve[0].value==.6,"Exact curve apply failed");}
        if(frame==62){const auto &curve=app.document_.patterns.front().notes.front().brightnessCurve;require(curve.size()==1 && curve[0].at==Beat(3,2) && curve[0].value==.6,"Curve time scale mouse apply failed");}
        if(frame==68){require(app.document_.patterns.front().notes.front().brightnessCurve.empty(),"Right click did not delete curve point");app.restoreHistory(false);require(app.document_.patterns.front().notes.front().brightnessCurve.size()==1,"Curve point delete undo failed");app.expressionEditorOpen_=false;std::cout<<"UI EXPRESSION CURVE PASS: drawing, dragging, single undo/redo, exact apply, time scale, right-click delete\n";}
        if(frame==71)require(app.spectrumFrame_==int(app.spectrumResult_->times.size())-1,"STFT frame numeric input not clamped");
        if(frame==77){require(bool(app.spectrumResult_) && !app.spectrumFuture_.valid() && !app.spectrumResult_->peaks.empty(),"Background spectrum analysis failed");require(app.spectrumFrame_==1 && app.spectrumSelectionFrame_==1 && app.spectrumSelection_.size()==app.spectrumResult_->framePeaks[1].size(),"Heatmap click did not select frame peaks");require(app.document_==original,"Analysis mutated project");}
        if(frame==81){require(app.document_.patterns.size()==original.patterns.size()+1 && app.document_.clips.size()==original.clips.size()+1,"Spectrum import mouse failed");const auto &notes=app.document_.patterns.back().notes;require(!notes.empty() && std::abs(1200*std::log2(notes.front().pitch.value/440))<1,"Imported spectral note Hz inaccurate");require(app.noteSelection_.size()==notes.size() && app.noteSelection_.contains(notes.front().id),"Spectral import retained old selection");auto imported=app.document_;app.restoreHistory(false);require(app.document_==original,"Spectral import undo failed");app.restoreHistory(true);require(app.document_==imported,"Spectral import redo failed");auto path=app.user_/"spectral-import.cwv";saveProject(imported,path);require(loadProject(path)==imported,"Spectral import save loss");original=app.document_;std::cout<<"UI SPECTRUM PASS: background STFT, heatmap tab/click, per-frame peaks, mouse import, exact Hz, undo/redo and save\n";}
        if(frame==87){require(app.document_.patterns.size()==original.patterns.size()+1 && app.document_.clips.size()==original.clips.size()+1,"Tracked import mouse failed");const auto &notes=app.document_.patterns.back().notes;require(!notes.empty() && notes.front().duration.value()>1.9 && notes.front().pitchCurve.size()>=2,"Tracked note lost timing or pitch curve");auto imported=app.document_;app.restoreHistory(false);require(app.document_==original,"Tracked import undo failed");app.restoreHistory(true);require(app.document_==imported,"Tracked import redo failed");auto path=app.user_/"spectral-tracks.cwv";saveProject(imported,path);require(loadProject(path)==imported,"Tracked import save loss");app.spectrumOpen_=false;std::cout<<"UI SPECTRAL TRACKS PASS: timed notes, pitch curve, mouse import, undo/redo and save\n";}
        if(frame==91){require(!app.spectralRenderedPath_.empty() && !app.spectralRenderFuture_.valid(),"Background resynthesis failed");auto rendered=SampleAsset::load(app.spectralRenderedPath_);auto source=SampleAsset::load(asset);require(rendered.stereo.size()==source.stereo.size(),"Rendered audio lost duration");double error=0;for(std::size_t i=0;i<source.stereo.size();++i)error=std::max(error,std::abs(double(source.stereo[i])-rendered.stereo[i]));require(error<1e-6,"Rendered WAV lost source phase");require(app.document_==original,"Resynthesis mutated project before import");app.previewAsset(app.spectralRenderedPath_);require(bool(app.assetPreview_),"Resynthesis audition did not start");std::array<float,512> block{};double tailEnergy=0;for(std::size_t frameAt=0;frameAt<rendered.frames();frameAt+=256){const auto count=std::uint32_t(std::min<std::size_t>(256,rendered.frames()-frameAt));app.assetPreview_->engine.process(block.data(),count);if(frameAt>rendered.frames()*3/4)for(unsigned j=0;j<count*2;++j)tailEnergy+=double(block[j])*block[j];}require(tailEnergy>1e-4,"Full-length resynthesis audition was silent or cut short");}
        if(frame==96){require(app.document_.channels.size()==original.channels.size()+1 && app.document_.clips.size()==original.clips.size()+1,"Resynthesis audio mouse import failed");auto imported=app.document_;app.restoreHistory(false);require(app.document_==original,"Resynthesis import undo failed");app.restoreHistory(true);require(app.document_==imported,"Resynthesis import redo failed");auto path=app.user_/"spectral-audio.cwv";saveProject(imported,path);require(loadProject(path)==imported,"Resynthesis audio project roundtrip failed");std::cout<<"UI SPECTRAL RESYNTHESIS PASS: background WAV, phase/length, audition, mouse import, undo/redo and save\n";}
        if(frame==108){require(app.spectralRegionOpen_ && !app.spectralRegionDragging_,"Shift drag did not open region editor");const auto pixelTolerance=1.1*app.spectrumResult_->analyzedSeconds/(app.spectrumHeatmapBox_[2]-app.spectrumHeatmapBox_[0]);require(std::abs(app.spectralRegionDraft_.startSeconds-.2*app.spectrumResult_->analyzedSeconds)<=pixelTolerance,"Region drag start exceeds one-pixel precision");require(std::abs(app.spectralRegionDraft_.endSeconds-.7*app.spectrumResult_->analyzedSeconds)<=pixelTolerance,"Region drag end exceeds one-pixel precision");}
        if(frame==111)require(app.spectralRegions_.size()==1 && app.spectralRegions_[0].gainDb==-12,"Region add mouse failed");
        if(frame==114)require(app.spectralRegions_.size()==1 && app.spectralRegions_[0].gainDb==-6 && app.spectralRenderedStale_,"Region apply/stale indication failed");
        if(frame==117)require(app.spectralRegions_.size()==1 && app.spectralRegions_[0].gainDb==-12,"Region undo mouse failed");
        if(frame==120)require(app.spectralRegions_.size()==1 && app.spectralRegions_[0].gainDb==-6,"Region redo mouse failed");
        if(frame==123)require(app.spectralRegions_.empty(),"Region delete mouse failed");
        if(frame==130){require(!app.spectralRenderFuture_.valid() && !app.spectralRenderedPath_.empty() && !app.spectralRenderedStale_,"Masked render failed or remained stale");auto rendered=SampleAsset::load(app.spectralRenderedPath_),source=SampleAsset::load(asset);double difference=0;for(std::size_t i=0;i<source.stereo.size();++i)difference=std::max(difference,std::abs(double(source.stereo[i])-rendered.stereo[i]));require(difference>.01,"Time-frequency edits did not change rendered audio");app.spectralRegionOpen_=false;app.spectrumOpen_=false;std::cout<<"UI SPECTRAL MASK PASS: Shift drag, add/apply/delete, local undo/redo, stale render and masked WAV\n";}
        if(frame==144){require(app.document_.channels[0].sampler.resamplingQuality==1,"Sinc quality mouse selection failed");auto edited=app.document_;app.restoreHistory(false);require(app.document_==original,"Sinc quality undo failed");app.restoreHistory(true);require(app.document_==edited,"Sinc quality redo failed");auto path=app.user_/"sampler-sinc-ui.cwv";saveProject(edited,path);require(loadProject(path)==edited,"Sinc quality GUI persistence failed");app.play();require(app.playing_,"Sinc project playback failed");std::vector<float> audio(12000);app.engine_.process(audio.data(),6000);double energy=0;for(auto value:audio)energy+=double(value)*value;require(energy>.1 && !app.engine_.takePluginProcessingError(),"Sinc GUI playback silent or failed");app.stop();std::cout<<"UI SAMPLER SINC PASS: mouse quality selection, undo/redo, save and audible engine render\n";}
        if(frame==154){require(app.document_.mixer[0].reverbEnabled,"Reverb mouse toggle failed");auto edited=app.document_;app.restoreHistory(false);require(app.document_==original,"Reverb undo failed");app.restoreHistory(true);require(app.document_==edited,"Reverb redo failed");}
        if(frame==159){require(app.document_.mixer[0].limiterEnabled,"Limiter mouse toggle failed");app.play();require(app.engine_.latencyFrames()==240,"GUI limiter latency not prepared");std::vector<float> audio(12000);app.engine_.process(audio.data(),6000);for(auto value:audio)require(std::isfinite(value) && std::abs(value)<=std::pow(10.,-1./20)+1e-6,"GUI Master limiter ceiling exceeded");app.stop();}
        if(frame==169){require(app.document_.mixer[0].limiterLookaheadMs==10 && !app.playing_,"Lookahead input or stopped rebuild failed");const auto file=app.user_/"builtin-effects-ui.cwv";saveProject(app.document_,file);require(loadProject(file)==app.document_,"Built-in effects GUI save loss");app.play();require(app.engine_.latencyFrames()==480,"Lookahead compensation not rebuilt");app.stop();app.builtinEffectsOpen_=false;std::cout<<"UI BUILTIN FX PASS: reverb/limiter mouse toggles, undo/redo, ceiling, lookahead rebuild and save\n";}
        if(frame==188){auto expected=original;for(auto &channel:expected.channels)channel.asset=pathToUtf8(std::filesystem::absolute(asset));require(app.document_==expected,"Resource UI changed notes or settings");app.restoreHistory(false);require(app.document_==original,"Resource UI undo failed");app.restoreHistory(true);require(app.document_==expected,"Resource UI redo failed");const auto file=app.user_/"relinked-ui.cwv";saveProject(app.document_,file);require(loadProject(file)==expected,"Resource UI persistence failed");app.play();require(app.playing_,"Relinked project not playable");std::vector<float> rendered(12000);app.engine_.process(rendered.data(),6000);require(std::any_of(rendered.begin(),rendered.end(),[](float v){return std::abs(v)>1e-5;}),"Relinked project silent");app.stop();std::cout<<"UI RESOURCE REPAIR PASS: automatic missing audit, mouse validation/apply, shared paths, undo/redo, save and audible playback\n";}
        if(frame==198){require(app.status_=="Foreground streaming failure","Background waveform hid an active processing failure");app.pluginFailure_=false;app.status_="Decoded sample waveform (peak envelope).";require(!app.waveformFuture_.valid() && app.waveform_.size()==256 && app.waveform_[0]==.5f && app.waveform_.back()==.5f,"Long GUI waveform failed");const auto saved=app.user_/"long-audio-ui.cwv";app.saveTo(saved);require(loadProject(saved)==app.document_,"Long GUI save changed musical data");std::cout<<"UI LONG AUDIO PASS: import beyond resident limit, undo/redo, streaming distant seek, background waveform and save\n";}


        if (frame == 39)
            std::cout << "UI interaction PASS: keyboard audio/release, cursor-centered Alt zoom, "
                         "Space stop/restart, browser drag replacement, typed mixer dB\n";
    }
};
} // namespace cw
