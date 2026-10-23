// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInput.h"
#include "core/Model.h"
#include <algorithm>
#include <unordered_map>
namespace cw {
class MidiTakeRecorder {
    std::string channel_;
    double origin_, last_;
    std::vector<Note> notes_;
    std::unordered_map<std::uint64_t, std::size_t> held_;
    void checkTime(double beat) {
        if (!std::isfinite(beat) || beat < last_ || beat > 1000000)
            throw std::invalid_argument("MIDI recording time moved backwards or is invalid");
        last_ = beat;
    }
    void end(std::size_t index, double beat) {
        auto &note = notes_[index];
        const auto length = beat - origin_ - note.start.value();
        note.duration = length <= 1. / 480 ? Beat{1, 480} : Beat::fromDouble(length);
    }

  public:
    MidiTakeRecorder(std::string channel, double origin)
        : channel_(std::move(channel)), origin_(origin), last_(origin) {
        if (channel_.empty() || !std::isfinite(origin) || origin < 0 || origin > 1000000)
            throw std::invalid_argument("Invalid MIDI recording origin");
    }
    double latestBeat() const {return last_;}
    double origin() const {
        return origin_;
    }
    const std::string &channel() const {
        return channel_;
    }
    std::size_t size() const {
        return notes_.size();
    }
    void capture(MidiAction action, double beat, std::optional<double> hz = {}) {
        checkTime(beat);
        if (action.on) {
            if (!hz)
                return; // Silent KBM keys do not enter the take.
            if (!std::isfinite(*hz) || *hz <= 0 || !std::isfinite(action.velocity) ||
                action.velocity <= 0 || action.velocity > 1 || held_.contains(action.id))
                throw std::invalid_argument("Invalid recorded MIDI note");
            if (notes_.size() >= 8192)
                throw std::runtime_error("MIDI take note limit reached");
            auto index = notes_.size();
            Note note{newId(),         Beat::fromDouble(beat - origin_),
                      Beat{1, 480},    Pitch{PitchBinding::AbsoluteHz, *hz, {}},
                      action.velocity, channel_};
            notes_.push_back(std::move(note));
            held_[action.id] = index;
        } else {
            auto found = held_.find(action.id);
            if (found != held_.end()) {
                end(found->second, beat);
                held_.erase(found);
            }
        }
    }
    void capturePitch(std::uint64_t id,double cents,double beat){
        checkTime(beat);if(!std::isfinite(cents) || std::abs(cents)>12800)throw std::invalid_argument("Invalid recorded pitch expression");
        const auto found=held_.find(id);if(found==held_.end())return;
        auto &note=notes_[found->second];const auto at=Beat::fromDouble(std::max(0.,beat-origin_-note.start.value()));
        if(!note.pitchCurve.empty() && note.pitchCurve.back().at==at){note.pitchCurve.back().cents=cents;return;}
        if(note.pitchCurve.size()>=4096)throw std::runtime_error("Recorded note pitch curve limit exceeded");
        note.pitchCurve.push_back({at,cents});
    }
    void captureExpression(MidiExpression event,double beat){
        checkTime(beat);if(!std::isfinite(event.value) || event.value<0 || event.value>1 || event.pitch)throw std::invalid_argument("Invalid recorded normalized expression");
        const auto found=held_.find(event.id);if(found==held_.end())return;auto &note=notes_[found->second];
        auto &curve=event.brightness?note.brightnessCurve:note.pressureCurve;const auto at=Beat::fromDouble(std::max(0.,beat-origin_-note.start.value()));
        if(!curve.empty() && curve.back().at==at){curve.back().value=event.value;return;}
        if(curve.size()>=4096)throw std::runtime_error("Recorded expression curve limit exceeded");curve.push_back({at,event.value});
    }
    std::vector<Note> snapshot(double beat) const {
        if(!std::isfinite(beat) || beat<origin_ || beat>1000000)throw std::invalid_argument("Invalid MIDI snapshot time");
        auto copy=*this;
        for(const auto &[id,index]:copy.held_){(void)id;copy.end(index,beat);}
        return copy.notes_;
    }
    const std::vector<Note> &finish(double beat) {
        checkTime(beat);
        for (const auto &[id, index] : held_) {
            (void)id;
            end(index, beat);
        }
        held_.clear();
        return notes_;
    }
};
} // namespace cw
