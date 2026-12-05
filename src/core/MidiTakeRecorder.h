// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInput.h"
#include "core/ClipSourceWindow.h"
#include "core/NoteCurveEdit.h"
#include "core/Model.h"
#include <algorithm>
#include <unordered_map>
#include <numeric>
namespace cw {
class MidiTakeRecorder {
    std::string channel_;
    double origin_, last_;
    bool independentExpression_;
    std::vector<Note> notes_;
    std::array<double,16> master_{};
    std::vector<Pattern::MasterPitchEvent> masterPitch_;
    std::array<std::optional<double>,16> masterPressure_{},masterBrightness_{};
    std::vector<Pattern::MasterExpressionEvent> masterExpression_;
    std::unordered_map<std::uint64_t, std::size_t> held_;
    void checkTime(double beat) {
        if (!std::isfinite(beat) || beat < last_ || beat > 1000000)
            throw std::invalid_argument("MIDI recording time moved backwards or is invalid");
        last_ = beat;
    }
    void end(Note &note, double beat) const {
        const auto length = beat - origin_ - note.start.value();
        const auto endpoint=Beat::fromDouble(beat-origin_);
        const auto divisor=std::gcd(endpoint.denominator,note.start.denominator);
        const auto duration=Beat(endpoint.numerator*(note.start.denominator/divisor)-note.start.numerator*(endpoint.denominator/divisor),
                                 endpoint.denominator*(note.start.denominator/divisor));
        // Do not quantize a timestamped short note up to an editing-grid cell.
        // Keep the legacy positive placeholder only for simultaneous on/off.
        note.duration = duration.numerator>0 ? duration : length>0 ? Beat{1,1000000} : Beat{1,480};
        if(note.midiKeyRelease){
            const auto logicalEnd=note.start.value()+note.duration.value();
            if(logicalEnd<=1000000)note.midiKeyRelease->logicalEndAnchor=Beat::fromDouble(logicalEnd);
            else note.midiKeyRelease->logicalEndAnchor.reset();
        }
    }

  public:
    MidiTakeRecorder(std::string channel, double origin, bool independentExpression=false)
        : channel_(std::move(channel)), origin_(origin), last_(origin), independentExpression_(independentExpression) {
        if (channel_.empty() || !std::isfinite(origin) || origin < 0 || origin > 1000000)
            throw std::invalid_argument("Invalid MIDI recording origin");
    }
    bool recordsIndependentExpression() const noexcept {return independentExpression_;}
    double latestBeat() const {return last_;}
    const std::vector<Pattern::MasterPitchEvent> &masterPitch() const {return masterPitch_;}
    // GUI recording owner. This is the manager component already projected by
    // MidiPerformance onto the affected logical input channel, not a CC byte.
    void captureMasterPitch(unsigned source,double cents,double beat){
        if(source>15 || !std::isfinite(cents) || std::abs(cents)>12800)
            throw std::invalid_argument("Invalid recorded master pitch");
        checkTime(beat);if(master_[source]==cents)return;
        const auto at=Beat::fromDouble(beat-origin_);
        auto same=masterPitch_.rbegin();
        for(;same!=masterPitch_.rend() && same->at==at;++same)if(same->midiChannel==source)break;
        if(same!=masterPitch_.rend() && same->at==at && same->midiChannel==source)same->cents=cents;
        else{
            if(masterPitch_.size()>=65536)throw std::runtime_error("Recorded master pitch event limit exceeded");
            masterPitch_.push_back({newId(),at,channel_,source,cents});
        }
        master_[source]=cents;
    }
    std::vector<Pattern::MasterPitchEvent> masterPitchSnapshot(double beat,bool includeEnd=true) const {
        if(!std::isfinite(beat) || beat<origin_ || beat>1000000)throw std::invalid_argument("Invalid MIDI master snapshot time");
        const auto cutoff=Beat::fromDouble(beat-origin_).value();
        const auto last=includeEnd?std::upper_bound(masterPitch_.begin(),masterPitch_.end(),cutoff,[](double at,const auto &e){return at<e.at.value();}):
            std::lower_bound(masterPitch_.begin(),masterPitch_.end(),cutoff,[](const auto &e,double at){return e.at.value()<at;});
        return {masterPitch_.begin(),last};
    }
    const std::vector<Pattern::MasterExpressionEvent> &masterExpression() const {return masterExpression_;}
    void captureMasterExpression(unsigned source,double value,bool brightness,double beat){
        if(source>15 || !std::isfinite(value) || value<0 || value>1 || !std::isfinite(beat) || beat<last_ || beat>1000000)
            throw std::invalid_argument("Invalid recorded master expression");
        auto &cached=brightness?masterBrightness_[source]:masterPressure_[source];
        if(cached && *cached==value){checkTime(beat);return;}
        const auto at=Beat::fromDouble(beat-origin_);
        auto same=masterExpression_.rbegin();
        for(;same!=masterExpression_.rend() && same->at==at;++same)if(same->midiChannel==source && same->brightness==brightness)break;
        const bool replace=same!=masterExpression_.rend() && same->at==at && same->midiChannel==source && same->brightness==brightness;
        if(!replace && masterExpression_.size()>=65536)throw std::runtime_error("Recorded master expression event limit exceeded");
        if(replace)same->value=value;
        else masterExpression_.push_back({newId(),at,channel_,source,value,brightness});
        checkTime(beat);cached=value;
    }
    // A completed pass owns [origin, cutoff); events on the next boundary
    // remain in the unfolded take rather than modifying the previous pass.
    std::vector<Pattern::MasterExpressionEvent> masterExpressionSnapshot(double beat) const {
        if(!std::isfinite(beat) || beat<origin_ || beat>1000000)throw std::invalid_argument("Invalid MIDI master expression snapshot time");
        const auto end=std::lower_bound(masterExpression_.begin(),masterExpression_.end(),Beat::fromDouble(beat-origin_),[](const auto &event,Beat at){return event.at.value()<at.value();});
        return {masterExpression_.begin(),end};
    }
    double origin() const {
        return origin_;
    }
    const std::string &channel() const {
        return channel_;
    }
    std::size_t size() const {
        return notes_.size();
    }
    void capturePhysicalRelease(MidiAction action,double beat,std::uint64_t order,const std::string &captureId,bool zeroVelocityNoteOn){
        checkTime(beat);
        const auto found=held_.find(action.id);if(found==held_.end() || !order)return;
        auto &note=notes_[found->second];
        if(action.on || action.sourceChannel!=note.midiChannel || order>1000000 || !note.midiOrder || order<=note.midiOrder ||
           captureId!=note.midiCaptureId || !std::isfinite(action.velocity) || action.velocity<0 || action.velocity>1 ||
           (zeroVelocityNoteOn && action.velocity!=0) || note.midiKeyRelease)
            throw std::invalid_argument("Invalid MIDI physical release");
        note.midiKeyRelease=NoteKeyRelease{Beat::fromDouble(beat-origin_),note.start,order,unsigned(std::lround(action.velocity*127)),zeroVelocityNoteOn};
    }
    void capture(MidiAction action, double beat, std::optional<double> hz = {},std::uint64_t order=0,const std::string &captureId={},bool mpeMember=false) {
        checkTime(beat);
        if (action.on) {
            if (!hz)
                return; // Silent KBM keys do not enter the take.
            if (!std::isfinite(*hz) || *hz <= 0 || !std::isfinite(action.velocity) ||
                action.velocity <= 0 || action.velocity > 1 || action.sourceChannel>15 || held_.contains(action.id))
                throw std::invalid_argument("Invalid recorded MIDI note");
            if (notes_.size() >= 8192)
                throw std::runtime_error("MIDI take note limit reached");
            auto index = notes_.size();
            Note note{newId(),         Beat::fromDouble(beat - origin_),
                      Beat{1, 480},    Pitch{PitchBinding::AbsoluteHz, *hz, {}},
                      action.velocity, channel_};
            note.midiChannel=action.sourceChannel;
            note.mpeMember=mpeMember;
            const auto member=action.pitchCents-master_[action.sourceChannel];
            if(!std::isfinite(member) || std::abs(member)>25600)throw std::invalid_argument("Invalid recorded initial pitch");
            if(member!=0)note.pitchCurve.push_back({Beat{},member,true});
            if(order){if(order>1000000 || captureId.empty() || captureId.size()>128)throw std::invalid_argument("Invalid MIDI capture order");note.midiOrder=order;note.midiOrderAt=note.start;note.midiCaptureId=captureId;}
            notes_.push_back(std::move(note));
            held_[action.id] = index;
        } else {
            auto found = held_.find(action.id);
            if (found != held_.end()) {
                auto &note=notes_[found->second];
                if(order && (order>1000000 || !note.midiOrder || order<=note.midiOrder || captureId!=note.midiCaptureId))
                    throw std::invalid_argument("Invalid MIDI release capture order");
                end(notes_[found->second], beat);
                const auto endpoint=Beat::fromDouble(beat-origin_);
                if(order && endpoint.value()>note.start.value()){
                    note.midiOffOrder=order;note.midiOffOrderAt=endpoint;
                }
                held_.erase(found);
            }
        }
    }
    // Keep recorded values until the next MIDI message. Manual curves retain
    // their own interpolation settings.
    void capturePitch(std::uint64_t id,double cents,double beat){
        checkTime(beat);if(!std::isfinite(cents) || std::abs(cents)>25600)throw std::invalid_argument("Invalid recorded pitch expression");
        const auto found=held_.find(id);if(found==held_.end())return;
        auto &note=notes_[found->second];cents-=master_[note.midiChannel];
        if(std::abs(cents)>25600)throw std::invalid_argument("Invalid recorded member pitch");
        // Master-only input changes must not duplicate a constant member lane.
        if(!masterPitch_.empty() && cents==(note.pitchCurve.empty()?0:note.pitchCurve.back().cents))return;
        const auto at=Beat::fromDouble(std::max(0.,beat-origin_-note.start.value()));
        if(!note.pitchCurve.empty() && note.pitchCurve.back().at==at){note.pitchCurve.back().cents=cents;return;}
        const bool initial=note.pitchCurve.empty() && at.value()>0;
        if(note.pitchCurve.size()+(initial?2u:1u)>4096)throw std::runtime_error("Recorded note pitch curve limit exceeded");
        if(initial)note.pitchCurve.reserve(2);
        if(initial)note.pitchCurve.push_back({Beat{},0,true});
        note.pitchCurve.push_back({at,cents,true});
    }
    void captureExpression(MidiExpression event,double beat,bool memberOnly=false){
        if(memberOnly && event.memberValue!=-1){
            if(!std::isfinite(event.memberValue) || event.memberValue<0 || event.memberValue>1)throw std::invalid_argument("Invalid recorded member expression");
            event.value=event.memberValue;
        }
        checkTime(beat);if(!std::isfinite(event.value) || event.value<0 || event.value>1 || event.pitch)throw std::invalid_argument("Invalid recorded normalized expression");
        const auto found=held_.find(event.id);if(found==held_.end())return;auto &note=notes_[found->second];
        auto &curve=event.brightness?note.brightnessCurve:note.pressureCurve;const auto at=Beat::fromDouble(std::max(0.,beat-origin_-note.start.value()));
        if(memberOnly && event.memberValue>=0 && ((!curve.empty() && curve.back().value==event.value) || (curve.empty() && event.value==(event.brightness?64./127:0))))return;
        if(!curve.empty() && curve.back().at==at){curve.back().value=event.value;return;}
        const bool initial=curve.empty() && at.value()>0;
        if(curve.size()+(initial?2u:1u)>4096)throw std::runtime_error("Recorded expression curve limit exceeded");
        if(initial)curve.reserve(2);
        if(initial)curve.push_back({Beat{},event.brightness?64./127:0,true});
        curve.push_back({at,event.value,true});
    }
    std::vector<Note> snapshot(double beat) const {
        if(!std::isfinite(beat) || beat<origin_ || beat>1000000)throw std::invalid_argument("Invalid MIDI snapshot time");
        const auto cutoff=Beat::fromDouble(beat-origin_);
        std::vector<Note> result;
        for(const auto &note:notes_){
            if(note.start.value()>=cutoff.value())break;
            auto &copy=result.emplace_back(note);
            if(copy.midiKeyRelease && copy.midiKeyRelease->at.value()>=cutoff.value())
                copy.midiKeyRelease.reset();
            if(copy.midiOffOrder && copy.midiOffOrderAt.value()>=cutoff.value()){
                copy.midiOffOrder=0;
                copy.midiOffOrderAt={};
            }
            const auto remaining=beatDifference(cutoff,note.start);
            const auto beforeCutoff=[&](const auto &point){
                return beatDifferenceLess(beatDifference(point.at,Beat{}),remaining);
            };
            auto trim=[&](auto &curve,double neutral){
                if(!curve.empty() && !beforeCutoff(curve.back()))
                    curve.erase(std::partition_point(curve.begin(),curve.end(),beforeCutoff),curve.end());
                if(curve.size()==1 && curve.front().at==Beat{} && curvePointValue(curve.front())==neutral)
                    curve.clear();
            };
            trim(copy.pitchCurve,0);
            trim(copy.pressureCurve,0);
            trim(copy.brightnessCurve,64./127);
            trim(copy.volumeCurve,1.);
        }
        // Held notes have a placeholder duration. Closed notes can also cross
        // the cutoff when input was drained before the completed-pass snapshot.
        for(const auto &[id,index]:held_){
            (void)id;
            if(index<result.size())end(result[index],beat);
        }
        for(auto &note:result)
            if(note.start.value()+note.duration.value()>cutoff.value())end(note,beat);
        return result;
    }
    const std::vector<Note> &finish(double beat) {
        checkTime(beat);
        for (const auto &[id, index] : held_) {
            (void)id;
            end(notes_[index], beat);
        }
        held_.clear();
        return notes_;
    }
};
} // namespace cw
