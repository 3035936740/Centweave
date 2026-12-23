// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sampler/SincVoice.h"
#include "instruments/sampler/StreamedSample.h"
#include "instruments/sampler/SamplerTempo.h"
#include "instruments/sampler/TempoOnsetPool.h"
#include "engine/TempoWarp.h"
#ifdef CW_TEMPO_STAGE_TRACE
#include "engine/TempoStageTrace.h"
#endif
#include <algorithm>
#include <bit>
#include <limits>
#include <thread>
#include <utility>
#ifdef CW_TEMPO_INVERSE_WORKER
#include <cstdlib>
#endif
namespace cw {
SamplerInstrument::SampleStorage::SampleStorage(const std::filesystem::path &source,double rate,
                                               const SamplerSettings &settings,bool offline,SampleLoadMode mode){
    if(!settings.tempoSync){
        // Capture before decoding so a file edited during preparation will
        // invalidate this receiver's PCM on the next settings change.
        std::error_code error;
        path=std::filesystem::absolute(source,error);
        if(!error)bytes=std::filesystem::file_size(path,error);
        if(!error)modified=std::filesystem::last_write_time(path,error);
        if(error)path.clear();
    }
    // A drag builds successive receivers on the same playback compiler thread.
    // Reuse only immutable resident PCM. A stream has a private reader and
    // the cache must never extend the lifetime of an old recording.
    struct LastSample {
        std::filesystem::path path;
        std::uintmax_t bytes=0;
        std::filesystem::file_time_type modified{};
        SampleProcessing processing;
        std::weak_ptr<const SampleAsset> asset;
    };
    static thread_local LastSample last;
    const bool reusable=!offline && mode==SampleLoadMode::Automatic && !path.empty();
    if(reusable && path==last.path && bytes==last.bytes && modified==last.modified &&
       settings.processing==last.processing){
        asset=last.asset.lock();
        if(asset)return;
    }
    auto sample=settings.tempoSync?prepareTempoSample(source,rate,settings):SampleAsset::loadForPlayback(source,offline,mode);
    sample.applyProcessing(source,settings.processing);
    asset=std::make_shared<const SampleAsset>(std::move(sample));
    if(reusable && !asset->stream)last={path,bytes,modified,settings.processing,asset};
}
bool SamplerInstrument::SampleStorage::current() const{
    std::error_code error;
    return !path.empty() && std::filesystem::file_size(path,error)==bytes && !error &&
        std::filesystem::last_write_time(path,error)==modified && !error;
}
std::unique_ptr<SamplerInstrument> SamplerInstrument::withStoppedSettings(const SamplerSettings &settings) const{
    if(settings_.tempoSync || settings.tempoSync || settings_.processing!=settings.processing)return {};
    // A stream has one audio reader and permanently pins both region ends.
    // Moving either end needs a new cache so old pins cannot accumulate.
    if(sample_.stream && (sample_.stream->failed() || settings_.startSeconds!=settings.startSeconds ||
                          settings_.endSeconds!=settings.endSeconds))return {};
    if(!sampleStorage_.current())return {};
    return std::unique_ptr<SamplerInstrument>(new SamplerInstrument(sampleStorage_,sampleRate_,settings,false,nullptr));
}
SamplerInstrument::SamplerInstrument(const std::filesystem::path &path, double rate,
                                     const SamplerSettings &settings,bool offline,SampleLoadMode mode,const Document *timeline)
    : SamplerInstrument(SampleStorage(path,rate,settings,offline,mode),rate,settings,offline,timeline) {}
SamplerInstrument::SamplerInstrument(SampleStorage storage,double rate,
                                     const SamplerSettings &settings,bool offline,const Document *timeline)
    : sampleStorage_(std::move(storage)), sample_(*sampleStorage_.asset),
      settings_(settings), sampleRate_(rate), fineTuneFactor_(std::exp2(settings.fineCents/1200)),
      newVoiceEnvelope_{settings.attack*rate,settings.decay*rate,settings.sustain,settings.release*rate} {
    validateSampler(settings_);
    if (!std::isfinite(rate) || rate < 8000 || rate > 384000)
        throw std::invalid_argument("Invalid sampler output rate");
    toneCoefficient_=-std::expm1(-6.283185307179586*1200/rate);
    auto start = settings.tempoSync?0:settings.startSeconds * sample_.sampleRate;
    auto end = settings.tempoSync || settings.endSeconds == 0 ? double(sample_.frames())
                                        : settings.endSeconds * sample_.sampleRate;
    if (start >= sample_.frames() || end > sample_.frames() + 1e-6)
        throw std::invalid_argument("Sample start/end must select at least two available frames");
    first_ = std::size_t(start);
    end_ = std::min(sample_.frames(), std::size_t(end));
    if (end_ < first_ || end_ - first_ < 2)
        throw std::invalid_argument("Sample region too short");
    if(sample_.stream){
        sample_.stream->warm(first_,std::min(end_,first_+StreamedSample::pageFrames*4),true);
        sample_.stream->warm(end_>StreamedSample::pageFrames*4?std::max(first_,end_-StreamedSample::pageFrames*4):first_,end_,true);
    }
    if(settings_.tempoSync){
#ifdef CW_TEMPO_INVERSE_WORKER
        if(rate==48000 && settings_.tempoVoices>1 && std::getenv("CENTWEAVE_TEMPO_INVERSE_WORKER")
           && std::getenv("CENTWEAVE_TEMPO_INVERSE_INTERLEAVE"))
            interleavedTempoBlocks_=std::make_unique_for_overwrite<TempoRenderBlock[]>(settings_.tempoVoices);
#endif
        if(!timeline)throw std::invalid_argument("Tempo sampler requires an immutable project timeline");
#ifndef CW_TEMPO_INVERSE_WORKER
        if(!offline && settings_.tempoVoices>1)
            tempoSharedBlocks_=std::make_unique_for_overwrite<TempoRenderBlock[]>(settings_.tempoVoices);
#endif
        // The replay worker may have reopened a changed file at the same path.
        // Compare a precomputed PCM signature when exchanging audio-owned workspaces.
        tempoPcmSignature_=14695981039346656037ull;
        for(const float value:sample_.stereo){
            tempoPcmSignature_^=std::bit_cast<std::uint32_t>(value);
            tempoPcmSignature_*=1099511628211ull;
            boundedTempoPcm_&=std::abs(value)<=8.f;
        }
        // A prepared processor can cross between staging and playback owners.
        tempoTimeline_=TempoMap(*timeline);
        const TempoWarpMap mapping(*timeline,rate,settings_.sourceBpm,0,0,settings_.playbackRate);
        tempoIdentityMapping_=mapping.unitRate();
        warped_[0]=std::make_unique<TempoStretchVoice>(sampleStorage_.asset,mapping,256,settings_.loop);
        for(unsigned i=1;i<settings_.tempoVoices;++i)warped_[i]=warped_[0]->unpreparedSibling();
#ifndef CW_TEMPO_INVERSE_WORKER
        // Keep the configured root onset separate from active voices so it
        // survives a different first pitch, release, or a change of owner.
        const auto rootFactor=pitchStep(settings_.rootHz);
        if(!offline && rootFactor && (!mapping.unitRate() || *rootFactor!=1)){
            try{
                auto factory=warped_[0]->onsetSiblingFactory();
                auto seed=factory(*rootFactor);
                if(seed->setOriginFrame(0,0) && seed->setPitchFactor(*rootFactor) &&
                   seed->seek(0) && seed->hasReusablePrimedOnset()){
                    // The first free slot can play the configured root without
                    // copying its spectral history in the first device callback.
                    warped_[0]->reusePrimedOnset(*seed,0,0,0,*rootFactor);
                    tempoNativeStart_=std::move(seed);
                    if(tempoSharedBlocks_){
                        auto block=std::make_unique<RenderedTempoOnset>();
                        block->after=warped_[0]->unpreparedSibling();
                        block->after->setComputationLane(0);
                        if(block->after->reusePrimedOnset(*tempoNativeStart_,0,0,0,*rootFactor) &&
                           block->after->process(block->samples))nativeTempoBlock_=std::move(block);
                    }
                }
            }catch(const std::bad_alloc &){
                // This reserve is optional. Active voices already own their workspace.
            }
        }
#endif
        if(!offline)startRealtimeStreaming();
    }
    if(settings_.resamplingQuality==1 && !settings_.tempoSync)
        for(auto &voice:sinc_)voice=std::make_unique<SincVoice>(sample_,first_,end_,settings_.loop,settings_.reverse);
}
SamplerInstrument::~SamplerInstrument()=default;
void SamplerInstrument::warmReplayVoices(){
    if(sample_.stream)for(const auto &voice:voices_)
        if(voice.id)prefetchPosition(voice.position,voice.step,true);
}
void SamplerInstrument::startRealtimeStreaming(){
    if(sample_.stream)sample_.stream->startRealtime();
    if(settings_.tempoSync && !tempoRefill_){
        const auto makePool=[&](unsigned burstFrames,unsigned pitchSlots=0){
            return std::make_unique<TempoOnsetPool>(warped_[0]->unpreparedSibling(),
                settings_.tempoVoices,settings_.rootHz,settings_.fineCents,burstFrames,pitchSlots,tempoNativeStart_);
        };
        // Score lookahead can keep every prepared slot occupied. An audition
        // must not depend on consuming or invalidating future score notes.
        // Voices cap simultaneous sound, while the score pool can prepare a
        // short run of successive onsets in advance even on a monophonic track.
        auto timelinePool=makePool(unsigned(sampleRate_/20));
        tempoAuditionRefill_=makePool(0,std::min(settings_.tempoVoices,4u));
        tempoRefill_=std::move(timelinePool);
#ifndef CW_TEMPO_INVERSE_WORKER
        try{
            for(auto &start:recentTempoStarts_)start=warped_[0]->unpreparedSibling();
        }catch(const std::bad_alloc &){
            for(auto &start:recentTempoStarts_)start.reset();
        }
#ifndef CW_TEMPO_STAGE_TRACE
        // The current-frame path uses the existing process-wide pair. Its
        // private workspaces, including FFT plans, are created off audio.
        if(boundedTempoPcm_ && settings_.tempoVoices>1 && sampleRate_<=96000 && std::thread::hardware_concurrency()>=4){
            try{tempoColdWorkers_=std::make_unique<TempoColdStartWorkers>(*warped_[0]);}
            catch(const std::bad_alloc &){} // Immediate synchronous start remains available.
        }
#endif
#endif
        // Discard the private replay's synchronous preparation counters.
        tempoPreparationMisses_.store(0,std::memory_order_relaxed);
        tempoPreparedStarts_.store(0,std::memory_order_relaxed);
    }
}
bool SamplerInstrument::realtimeStreamingReady() const noexcept {
    return (!sample_.stream || sample_.stream->realtime()) && (!settings_.tempoSync || bool(tempoRefill_));
}
NoteReadiness SamplerInstrument::replayVoiceReadiness() const noexcept {
    if(!sample_.stream)return NoteReadiness::Ready;
    if(sample_.stream->failed())return NoteReadiness::Failed;
    bool ready=true;
    for(const auto &voice:voices_)if(voice.id){
        const auto status=positionReadiness(voice.position,voice.step);
        if(status==NoteReadiness::Failed)return status;
        ready=ready && status==NoteReadiness::Ready;
    }
    return ready?NoteReadiness::Ready:NoteReadiness::Pending;
}
void SamplerInstrument::prefetchPosition(double position,double step,bool wait) const{
    if(!sample_.stream || !std::isfinite(position) || !std::isfinite(step))return;
    if(settings_.loop){const auto length=double(end_-first_);position=first_+std::fmod(std::fmod(position-first_,length)+length,length);}
    if(position<first_ || position>=end_)return;
    const auto center=std::size_t(position),radius=std::size_t(std::min(double(StreamedSample::pageFrames*32),std::ceil(std::abs(step)*(sampleRate_*.25+256))+4096));
    const auto begin=center>radius?std::max(first_,center-radius):first_,end=std::min(end_,center+radius+1);
    if(wait)sample_.stream->warm(begin,end);else sample_.stream->request(begin,end);
    if(settings_.loop && (begin==first_ || end==end_)){
        const auto otherBegin=begin==first_?(end_>radius?std::max(first_,end_-radius):first_):first_;
        const auto otherEnd=begin==first_?end_:std::min(end_,first_+radius);
        if(wait)sample_.stream->warm(otherBegin,otherEnd);else sample_.stream->request(otherBegin,otherEnd);
    }
}
double SamplerInstrument::historyPosition(const NotePlaybackHistory &history) const noexcept {
    const int direction=settings_.reverse?-1:1;
    return (settings_.reverse?double(end_-1):double(first_))+history.sampleOffsetSeconds*sample_.sampleRate*direction+
        history.frequencySeconds*double(sample_.sampleRate)/settings_.rootHz*fineTuneFactor_*settings_.playbackRate*direction;
}
void SamplerInstrument::prefetchNote(double hz,double seconds,bool wait){prefetchNoteWithHistory(hz,{seconds,hz*seconds},wait);}
void SamplerInstrument::prefetchNoteWithHistory(double hz,const NotePlaybackHistory &history,bool wait){
    if(!sample_.stream || !std::isfinite(hz) || hz<=0 || !std::isfinite(history.seconds) || history.seconds<0 || !std::isfinite(history.frequencySeconds) || history.frequencySeconds<0 || !std::isfinite(history.sampleOffsetSeconds) || history.sampleOffsetSeconds<0 || history.sampleOffsetSeconds>86400)return;
    const auto step=double(sample_.sampleRate)/sampleRate_*hz*fineTuneFactor_/settings_.rootHz*settings_.playbackRate*(settings_.reverse?-1:1);
    prefetchPosition(historyPosition(history),step,wait);
}
NoteReadiness SamplerInstrument::noteReadiness(double hz,double seconds) noexcept {return noteReadinessWithHistory(hz,{seconds,hz*seconds});}
NoteReadiness SamplerInstrument::noteReadinessWithHistory(double hz,const NotePlaybackHistory &history) noexcept {
    if(!sample_.stream)return NoteReadiness::Ready;
    if(sample_.stream->failed() || !std::isfinite(history.seconds) || history.seconds<0 || !std::isfinite(history.frequencySeconds) || history.frequencySeconds<0 || !std::isfinite(history.sampleOffsetSeconds) || history.sampleOffsetSeconds<0 || history.sampleOffsetSeconds>86400)return NoteReadiness::Failed;
    const auto step=double(sample_.sampleRate)/sampleRate_*hz*fineTuneFactor_/settings_.rootHz*settings_.playbackRate*(settings_.reverse?-1:1);
    return positionReadiness(historyPosition(history),step);
}
NoteReadiness SamplerInstrument::positionReadiness(double position,double step) const noexcept {
    if(!sample_.stream)return NoteReadiness::Ready;
    if(sample_.stream->failed() || !std::isfinite(position) || !std::isfinite(step))return NoteReadiness::Failed;
    if(settings_.loop){const auto length=double(end_-first_);position=first_+std::fmod(std::fmod(position-first_,length)+length,length);}
    if(position<first_ || position>=end_)return NoteReadiness::Ready;
    prefetchPosition(position,step,false);
    const auto center=std::size_t(position),radius=std::size_t(std::min(double(StreamedSample::pageFrames*32),std::ceil(std::abs(step)*512)+4096));
    const auto begin=center>radius?std::max(first_,center-radius):first_,end=std::min(end_,center+radius+1);
    bool ready=sample_.stream->readyRange(begin,end);
    if(settings_.loop && begin==first_)ready=ready && sample_.stream->readyRange(end_>radius?std::max(first_,end_-radius):first_,end_);
    if(settings_.loop && end==end_)ready=ready && sample_.stream->readyRange(first_,std::min(end_,first_+radius));
    return ready?NoteReadiness::Ready:NoteReadiness::Pending;
}
bool SamplerInstrument::noteOn(std::uint64_t id,double hz,double velocity) {return noteOnWithMidi(id,hz,velocity,{});}
bool SamplerInstrument::noteOnWithMidi(std::uint64_t id, double hz, double velocity,MidiControlAddress address) {
    const auto *saved=settings_.tempoSync && tempoContextId_==id && tempoContextAudition_?
        pendingTempoAudition(id,tempoContextScope_):nullptr;
    const auto converted=saved?saved->pool->pitchFactor(hz,sampleRate_):pitchStep(hz);
    if(!id || !converted || !std::isfinite(velocity) || velocity<=0 || velocity>1)return false;
    const auto step=*converted;
    if(std::any_of(voices_.begin(),voices_.end(),[&](const auto &voice){return voice.id==id && voice.stage!=Stage::Release;}))return false;
    if(!beginMidiControls(address))return false;
    const auto state=controller(address,false);
    auto selected = voices_.begin();
    for (auto it = voices_.begin(); it != voices_.begin()+(settings_.tempoSync?settings_.tempoVoices:voices_.size()); ++it) {
        if (!it->id) {
            selected = it;
            break;
        }
        if ((it->stage == Stage::Release && selected->stage != Stage::Release) ||
            ((it->stage == Stage::Release) == (selected->stage == Stage::Release) &&
             it->age < selected->age))
            selected = it;
    }
    if (selected->id){
        if(selected->coldStartGroup)finishColdTempoStarts();
        ++stolen_;
    }
    const auto slot=std::size_t(selected-voices_.begin());
    if(tempoFollowerMask_){
        // This voice is being replaced; preserve only the voices that used it.
        tempoFollowerMask_&=~(std::uint32_t{1}<<slot);
        detachTempoDependants(unsigned(slot));
    }
    if(foreignTempo_[slot]){
        warped_[slot].swap(tempoHome_[slot]);
        foreignTempo_[slot]=false;
    }
    *selected = {};
    selected->shape=newVoiceEnvelope_;
    selected->tempoEnd=end_;
    selected->id = id;selected->midi=address;
    selected->age = ++clock_;
    selected->position = settings_.reverse && !settings_.tempoSync ? double(end_ - 1) : double(first_);
    selected->step = step;
    if(settings_.resamplingQuality && !settings_.tempoSync && !sinc_[std::size_t(selected-voices_.begin())]->reset(selected->position,step)){selected->id=0;resamplingError_.store(true);return false;}
    for(auto &old:voices_)if(&old!=&*selected && old.id==id)old.editTail=true;
    if(settings_.tempoSync){
        if(tempoContextId_==id && tempoContextAudition_){
            selected->auditionPool=tempoAuditionRefill_.get();
            if(saved){
                selected->shape=saved->shape;
                selected->tempoEnd=saved->end;
                selected->auditionPool=saved->pool;
                if(saved->pool!=tempoAuditionRefill_.get()){
                    tempoHome_[slot].swap(warped_[slot]);
                    foreignTempo_[slot]=true;
                }
            }
        }
        if(!startTempoVoice(*selected,hz)){selected->id=0;resamplingError_=true;return false;}
        // A partial chord should still use widely separated schedule positions.
        const auto lane=settings_.tempoVoices==1?8u:unsigned((slot*5)%8);
        if(!selected->coldStartGroup)warped_[slot]->setComputationLane(lane);
    }
    selected->velocity = velocity;
    selected->controller=state;selected->controllerGeneration=controllers_[state].generation;
    applyControls(*selected,controllers_[state].values);
    if (selected->shape.attackFrames == 0) {
        selected->envelope = 1;
        selected->stage = Stage::Decay;
    }
    return true;
}
bool SamplerInstrument::seekNote(std::uint64_t id,double hz,double velocity,double seconds) {
    return seekNoteWithHistory(id,hz,velocity,{seconds,hz*seconds});
}
bool SamplerInstrument::seekNoteWithHistory(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &history) {return seekNoteWithMidi(id,hz,velocity,history,{});}
bool SamplerInstrument::seekNoteWithMidi(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &history,MidiControlAddress address) {
    const double age=std::round(history.seconds*sampleRate_);
    if(!std::isfinite(history.seconds) || history.seconds<0 || !std::isfinite(history.frequencySeconds) || history.frequencySeconds<0 || !std::isfinite(history.sampleOffsetSeconds) || history.sampleOffsetSeconds<0 || history.sampleOffsetSeconds>86400 || !std::isfinite(age) || age>=double(UINT64_MAX))return false;
    if(settings_.tempoSync && age>=double(INT64_MAX))return false;
    auto position=historyPosition(history);if(!std::isfinite(position))return false;
    if(settings_.loop){const auto length=double(end_-first_);position=first_+std::fmod(std::fmod(position-first_,length)+length,length);}
    if(!settings_.tempoSync && (position<first_ || position>=end_))return false;
    if(settings_.tempoSync && tempoContextId_!=id)prepareTempoContext(id,{},std::int64_t(age),history);
    if(!noteOnWithMidi(id,hz,velocity,address))return false;
    for(auto &v:voices_)if(v.id==id && v.stage!=Stage::Release){
        if(!settings_.tempoSync)v.position=position;
        restoreEnvelope(v,history.seconds);
        if(settings_.resamplingQuality && !settings_.tempoSync && !sinc_[std::size_t(&v-voices_.data())]->reset(v.position,v.step)){v.id=0;resamplingError_.store(true);return false;}
        break;
    }
    return true;
}
std::optional<double> SamplerInstrument::pitchStep(double hz) const noexcept {
    hz*=fineTuneFactor_;
    if(!std::isfinite(hz) || hz<=0 || hz>=sampleRate_/2)return {};
    if(settings_.tempoSync){const auto factor=hz/settings_.rootHz;if(factor<.25 || factor>4)return {};return factor;}
    const auto step=double(sample_.sampleRate)/sampleRate_*hz/settings_.rootHz*settings_.playbackRate*(settings_.reverse?-1:1);
    if(!std::isfinite(step) || step==0 || (settings_.resamplingQuality && !SincVoice::supportsStep(step)))return {};
    return step;
}
PitchRetargetReadiness SamplerInstrument::midiPitchRetargetReadiness(std::uint64_t id,double hz) const {
    if(settings_.tempoSync)return PitchRetargetReadiness::Unsupported;
    for(const auto &v:voices_)if(id && v.id==id && v.stage!=Stage::Release){
        const auto step=pitchStep(hz);if(!step)return PitchRetargetReadiness::Unsupported;
        switch(positionReadiness(v.position,*step)){
            case NoteReadiness::Ready:return PitchRetargetReadiness::Ready;
            case NoteReadiness::Pending:return PitchRetargetReadiness::Pending;
            default:return PitchRetargetReadiness::Unsupported;
        }
    }
    return PitchRetargetReadiness::Inactive;
}
void SamplerInstrument::restoreEnvelope(Voice &v,double seconds) noexcept {
    const auto &shape=v.shape;
    const auto age=std::round(seconds*sampleRate_);
    const auto attack=std::ceil(shape.attackFrames),decay=std::max(1.,std::ceil(shape.decayFrames));
    if(age<attack){v.stage=Stage::Attack;v.envelopeFrame=std::uint64_t(age);v.envelope=age/shape.attackFrames;}
    else if(age-attack<decay){const auto at=age-attack;v.stage=Stage::Decay;v.envelopeFrame=std::uint64_t(at);v.envelope=at==0?1:1-(1-shape.sustain)*at/shape.decayFrames;}
    else{v.stage=Stage::Sustain;v.envelopeFrame=std::uint64_t(age-attack-decay);v.envelope=shape.sustain;}
}
void SamplerInstrument::setNoteVolume(std::uint64_t id,double value){
    if(auto *voice=editVoice(id))voice->noteVolume=value;
}
void SamplerInstrument::setNotePan(std::uint64_t id,double value){
    if(auto *voice=editVoice(id))voice->notePan=value;
}
double SamplerInstrument::voiceGain(Voice &v){if(v.editTailRemaining){const auto gain=v.editTailGain*double(v.editTailRemaining-1)/64;--v.editTailRemaining;if(!v.editTailRemaining)v.id=0;return v.lastGain=gain;}const auto target=envelope(v)*v.velocity*v.noteVolume;if(!v.editGainRemaining)return v.lastGain=target;const auto t=double(65-v.editGainRemaining)/64;--v.editGainRemaining;return v.lastGain=v.editGainFrom*(1-t)+target*t;}
const SamplerInstrument::Voice *SamplerInstrument::editVoice(std::uint64_t id) const noexcept {
    const Voice *result=nullptr;for(const auto &v:voices_)if(id && v.id==id && !v.editTail){if(!result || (result->stage==Stage::Release && v.stage!=Stage::Release) || ((result->stage==Stage::Release)==(v.stage==Stage::Release) && result->age<v.age))result=&v;}return result;
}
SamplerInstrument::Voice *SamplerInstrument::editVoice(std::uint64_t id) noexcept {return const_cast<Voice *>(static_cast<const SamplerInstrument *>(this)->editVoice(id));}
NoteReadiness SamplerInstrument::prepareMidiVoiceEdits(std::span<const MidiVoiceEdit> edits) const {
    if(settings_.tempoSync)return NoteReadiness::Failed;
    std::size_t needed=0;bool ready=true;
    for(const auto &e:edits){if(!e.after.active)continue;if(!e.id || e.address.channel>15 || !std::isfinite(e.velocity) || e.velocity<=0 || e.velocity>1)return NoteReadiness::Failed;
        const auto step=pitchStep(e.hz);if(!step || !std::isfinite(e.history.seconds) || e.history.seconds<0 || !std::isfinite(e.history.frequencySeconds) || e.history.frequencySeconds<0 || !std::isfinite(e.history.sampleOffsetSeconds) || e.history.sampleOffsetSeconds<0 || e.history.sampleOffsetSeconds>86400 || !std::isfinite(e.history.seconds*sampleRate_) || e.history.seconds*sampleRate_>=double(UINT64_MAX))return NoteReadiness::Failed;
        const auto *voice=editVoice(e.id);double position;
        if(voice && e.preserve)position=voice->position;
        else {if(!voice && e.preserve && e.before.active)continue;position=historyPosition(e.history);if(!std::isfinite(position))return NoteReadiness::Failed;if(settings_.loop){const auto length=double(end_-first_);position=first_+std::fmod(std::fmod(position-first_,length)+length,length);}if(position<first_ || position>=end_)continue;++needed;}
        const auto state=positionReadiness(position,*step);if(state==NoteReadiness::Failed)return state;ready&=state!=NoteReadiness::Pending;
    }
    if(needed>std::count_if(voices_.begin(),voices_.end(),[](const auto &v){return !v.id;}))return NoteReadiness::Failed;
    return ready?NoteReadiness::Ready:NoteReadiness::Pending;
}
void SamplerInstrument::applyMidiVoiceEdits(std::span<const MidiVoiceEdit> edits){
    for(const auto &e:edits)if(e.preserve)if(auto *voice=editVoice(e.id)){
        const auto state=controller(e.address,false);if(state<controllers_.size()){voice->controller=state;voice->controllerGeneration=controllers_[state].generation;applyControls(*voice,controllers_[state].values);}
    }
    for(const auto &e:edits)if(e.after.killed)if(auto *voice=editVoice(e.id))voice->id=0;
    for(const auto &e:edits)if(!e.after.active || !e.preserve)if(auto *voice=editVoice(e.id)){if(e.after.active){voice->editTail=true;voice->editTailGain=voice->lastGain;voice->editTailRemaining=64;voice->keyReleased=true;voice->sostenuto=false;voice->stage=Stage::Release;}else startRelease(*voice);}
    for(const auto &e:edits){if(!e.after.active)continue;auto *voice=editVoice(e.id);bool created=false;
        if(!voice || !e.preserve){if(!voice && e.preserve && e.before.active)continue;if(!seekNoteWithMidi(e.id,e.hz,e.velocity,e.history,e.address))continue;voice=editVoice(e.id);created=true;}
        if(!voice)continue;voice->playback=e.playback;voice->midi=e.address;const double previous=voice->lastGain;const bool resume=voice->stage==Stage::Release;
        if(resume)restoreEnvelope(*voice,e.history.seconds);if(e.pitch)if(const auto step=pitchStep(e.hz))voice->step=*step;
        if(e.velocityChanged || created)voice->velocity=e.velocity;
        voice->noteVolume=e.volume;
        if(e.pan)voice->notePan=*e.pan;
        if(created || resume || e.velocityChanged){voice->editGainFrom=created?0:previous;voice->editGainRemaining=64;}
        const auto state=controller(e.address,false);if(state==controllers_.size()){controllerError_=true;continue;}voice->controller=state;voice->controllerGeneration=controllers_[state].generation;applyControls(*voice,controllers_[state].values);
        voice->keyReleased=e.after.released;voice->sostenuto=e.after.sostenuto;releaseIfUnheld(*voice);
    }
}
void SamplerInstrument::setPitch(std::uint64_t id,double hz) {
    if(!id)return;
    if(tempoColdStartCount_ && std::ranges::any_of(voices_,[id](const auto &voice){return voice.id==id && voice.coldStartGroup;}))
        finishColdTempoStarts();
    const auto homeStep=pitchStep(hz);
    for(auto &v:voices_)if(v.id==id && v.stage!=Stage::Release){
        const auto step=v.auditionPool?v.auditionPool->pitchFactor(hz,sampleRate_):homeStep;
        if(!step || *step==v.step)continue;
        const auto slot=unsigned(&v-voices_.data());
        if(tempoFollowerMask_){
            if(tempoFollowerMask_&(std::uint32_t{1}<<slot))detachTempoFollower(slot);
            else detachTempoDependants(slot);
            if(!v.id)continue;
        }
        const auto previousStep=v.step;
        v.step=*step;
        if(!settings_.tempoSync)continue;
        auto &processor=*warped_[slot];
#ifndef CW_TEMPO_INVERSE_WORKER
        if(previousStep==1 && *step!=1 && processor.identityMapping()){
            const auto end=warped_.begin()+settings_.tempoVoices;
            const auto seed=std::find_if(warped_.begin(),end,[&](const auto &sibling){
                const auto i=unsigned(&sibling-warped_.data());
                return sibling && i!=slot && !(tempoFollowerMask_&(std::uint32_t{1}<<i)) &&
                       processor.reusePrimedPitchChange(*sibling,*step);
            });
            if(seed!=end){
                tempoReusedOnsets_.fetch_add(1,std::memory_order_relaxed);
                continue;
            }
        }
#else
        (void)previousStep;
#endif
        if(!processor.setPitchFactor(*step))resamplingError_=true;
    }
}

void SamplerInstrument::noteOff(std::uint64_t id) {
    for(auto &voice:voices_)if(id && voice.id==id && !voice.keyReleased){voice.keyReleased=true;releaseIfUnheld(voice);}
}
void SamplerInstrument::releaseAllNotes(std::uint64_t throughId) {
    for (const auto &voice : voices_) if (voice.id && voice.id<=throughId) noteOff(voice.id);
}
void SamplerInstrument::silence() {
    cancelColdTempoWorkers();
    tempoColdStartCount_=0;
    tempoFollowerMask_=0;
    tempoContextId_=0;voices_ = {};
}
void SamplerInstrument::rewindTempoScore(std::uint64_t auditionScope,bool recording) noexcept {
    cancelColdTempoWorkers();
    if(!tempoContextAudition_ || tempoContextScope_!=auditionScope)tempoContextId_=0;
    for(auto &voice:voices_)if(voice.id && voice.midi.context!=auditionScope){
        if(!recording)voice={};
        else if(!voice.keyReleased){voice.keyReleased=true;releaseIfUnheld(voice);}
    }
    for(auto &state:controllers_)if(state.active && state.address.context && state.address.context!=auditionScope)
        endMidiControls(state.address);
    controllerError_=false;
}
double SamplerInstrument::envelope(Voice &v) {
    const auto &shape=v.shape;
    switch (v.stage) {
    case Stage::Attack:
        v.envelope = std::min(1.0, double(++v.envelopeFrame) / shape.attackFrames);
        if (v.envelope >= 1) {
            v.stage = Stage::Decay;
            v.envelopeFrame = 0;
        }
        break;
    case Stage::Decay:
        v.envelope =
            shape.decayFrames == 0
                ? shape.sustain
                : 1 - (1 - shape.sustain) * std::min(1.0, double(++v.envelopeFrame) / shape.decayFrames);
        if (shape.decayFrames == 0 || v.envelopeFrame >= shape.decayFrames) {
            v.stage = Stage::Sustain;
            v.envelope = shape.sustain;
        }
        break;
    case Stage::Sustain:
        v.envelope = shape.sustain;
        break;
    case Stage::Release:
        v.envelope = v.releaseStart * std::max(0.0, 1 - double(++v.envelopeFrame) / shape.releaseFrames);
        if (v.envelope <= 0)
            v.id = 0;
        break;
    }
    return v.envelope;
}
void SamplerInstrument::mixVoice(Voice &voice,float *out,double left,double right,double gain) const noexcept {
    // The centered control is transparent. Keep tracking the low band so a
    // later gesture starts from the current signal, even after neutral blocks.
    voice.lowLeft+=toneCoefficient_*(left-voice.lowLeft);
    voice.lowRight+=toneCoefficient_*(right-voice.lowRight);
    if(voice.tone!=0){
        left+=voice.tone*(left-voice.lowLeft);
        right+=voice.tone*(right-voice.lowRight);
    }
    if (voice.notePan == 0.) {
        out[0] += float(left * gain * voice.ccLeft);
        out[1] += float(right * gain * voice.ccRight);
        return;
    }
    left *= voice.ccLeft;
    right *= voice.ccRight;
    const double mono = (left + right) * .5;
    const double leftPan = std::max(0., -voice.notePan);
    const double rightPan = std::max(0., voice.notePan);
    out[0] += float(std::lerp(left, mono, leftPan) * (1. - rightPan) * gain);
    out[1] += float(std::lerp(right, mono, rightPan) * (1. - leftPan) * gain);
}
void SamplerInstrument::mixTempoBlock(Voice &voice,TempoStretchVoice &source,float *output,
                                     std::span<const float> input) {
#ifdef CW_TEMPO_STAGE_TRACE
    const auto slot=std::size_t(&voice-voices_.data());
    const tempoTrace::VoiceScope traceVoice(settings_.tempoVoices==1?8u:unsigned((slot*5)%8));
    const tempoTrace::StageScope mixTimer(tempoTrace::Stage::Mix);
#endif
    const int count=int(input.size()/2);
    if(voice.stage==Stage::Sustain && !voice.editTailRemaining && !voice.editGainRemaining){
        // No events can change envelope or CC inside this render segment.
        voice.envelope=voice.shape.sustain;
        voice.lastGain=voice.envelope*voice.velocity*voice.noteVolume;
        for(int i=0;i<count;++i)
            mixVoice(voice,output+2*i,input[2*i],input[2*i+1],voice.lastGain);
    }else for(int i=0;i<count && voice.id;++i){
        const double gain=voiceGain(voice);
        if(!voice.id)break;
        mixVoice(voice,output+2*i,input[2*i],input[2*i+1],gain);
    }
    voice.position=source.sourceFrame();
    if(source.looping()){
        const double length=double(voice.tempoEnd-first_);
        voice.position=first_+std::fmod(std::fmod(voice.position-first_,length)+length,length);
    }else if(voice.position>double(voice.tempoEnd)+sampleRate_*.25){
        voice.id=0;
    }
}
void SamplerInstrument::renderTempo(Voice &voice,TempoStretchVoice &source,float *output,int frames) {
    TempoRenderBlock block;
    constexpr int blockFrames=int(std::tuple_size_v<TempoRenderBlock>/2);
    for(int offset=0;offset<frames && voice.id;offset+=blockFrames){
        const int count=std::min(blockFrames,frames-offset);
        const auto input=std::span(block.data(),count*2);
        if(!source.process(input)){
            voice.id=0;
            resamplingError_=true;
            break;
        }
        mixTempoBlock(voice,source,output+2*offset,input);
    }
}
#ifdef CW_TEMPO_INVERSE_WORKER
void SamplerInstrument::renderInterleavedTempo(float *output,int frames) {
    constexpr int blockFrames=int(std::tuple_size_v<TempoRenderBlock>/2);
    constexpr int quantum=64;
    for(int offset=0;offset<frames;offset+=blockFrames){
        const int count=std::min(blockFrames,frames-offset);
        for(int first=0;first<count;first+=quantum){
            const int length=std::min(quantum,count-first);
            for(std::size_t i=0;i<settings_.tempoVoices;++i){
                if(!voices_[i].id)continue;
                const auto part=std::span(interleavedTempoBlocks_[i].data()+2*first,2*length);
                if(!warped_[i]->process(part)){
                    voices_[i].id=0;
                    resamplingError_=true;
                }
            }
        }
        // Retire tails and sum in original voice order at the original
        // block boundary. Failed voices contribute none of this block.
        for(std::size_t i=0;i<settings_.tempoVoices;++i)
            if(voices_[i].id)mixTempoBlock(voices_[i],*warped_[i],output+2*offset,
                                         std::span(interleavedTempoBlocks_[i].data(),2*count));
    }
}
#endif
bool SamplerInstrument::sameTempoWorkspace(const SamplerInstrument &previous) const noexcept {
    return sample_.frames()==previous.sample_.frames() && tempoPcmSignature_==previous.tempoPcmSignature_ &&
        settings_.sourceBpm==previous.settings_.sourceBpm && settings_.playbackRate==previous.settings_.playbackRate &&
        settings_.loop==previous.settings_.loop;
}
bool SamplerInstrument::sameTempoAuditionWorkspace(const SamplerInstrument &previous) const noexcept {
    return tempoTimeline_==previous.tempoTimeline_ && sameTempoWorkspace(previous);
}
bool SamplerInstrument::canCarryTempoAudition(const SamplerInstrument &previous,std::uint64_t scope,
                                              const SamplerInstrument *outgoingWorkspaces) const noexcept {
    const auto &old=previous.settings_;
    if(!settings_.tempoSync || !old.tempoSync || sampleRate_!=previous.sampleRate_ ||
       bool(tempoAuditionRefill_)!=bool(previous.tempoAuditionRefill_) || retainedAuditionPoolCount_ ||
       interleavedTempoBlocks_ || previous.interleavedTempoBlocks_)return false;
    const bool differentWorkspace=!sameTempoAuditionWorkspace(previous);
    if(differentWorkspace && (!outgoingWorkspaces || outgoingWorkspaces->settings_!=old ||
       outgoingWorkspaces->sampleRate_!=previous.sampleRate_ || !outgoingWorkspaces->sameTempoAuditionWorkspace(previous)))return false;
    auto required=std::ranges::count_if(previous.voices_,[scope](const auto &voice){
        return voice.id && voice.midi.context==scope;
    });
    const auto free=std::count_if(voices_.begin(),voices_.begin()+settings_.tempoVoices,
        [](const auto &voice){return !voice.id;});
    if(settings_.tempoVoices!=old.tempoVoices)
        required+=std::ranges::count_if(previous.pendingAudition_,[scope](const auto &note){
            return note.id && note.scope==scope;
        });
    if(required>free)return false;
    return std::none_of(previous.voices_.begin(),previous.voices_.begin()+settings_.tempoVoices,
        [&](const auto &voice){
            return voice.id && voice.midi.context==scope &&
                std::ranges::any_of(voices_,[&](const auto &next){return next.id==voice.id;});
        });
}
void SamplerInstrument::carryTempoAudition(SamplerInstrument &previous,std::uint64_t scope,
                                           SamplerInstrument *outgoingWorkspaces) noexcept {
    finishColdTempoStarts();
    previous.finishColdTempoStarts();
    detachTempoFollowers();
    previous.detachTempoFollowers();
    const bool differentWorkspace=!sameTempoAuditionWorkspace(previous);
    // Carried voices keep their original tuning and pre-roll. New notes
    // always use the destination's configuration and capacity.
    const auto &oldSettings=previous.settings_;
    const bool sharePool=!differentWorkspace && settings_.tempoVoices==oldSettings.tempoVoices &&
        settings_.rootHz==oldSettings.rootHz && settings_.fineCents==oldSettings.fineCents;
    if(sharePool)tempoAuditionRefill_.swap(previous.tempoAuditionRefill_);
    pendingAudition_.swap(previous.pendingAudition_);
    auto free=voices_.begin();
    for(std::size_t i=0;i<previous.settings_.tempoVoices;++i){
        auto &old=previous.voices_[i];
        if(!old.id || old.midi.context!=scope)continue;
        free=std::find_if(free,voices_.begin()+settings_.tempoVoices,[](const auto &voice){return !voice.id;});
        const auto slot=std::size_t(free-voices_.begin());
        const bool bound=old.controller<previous.controllers_.size() &&
            previous.controllers_[old.controller].active && previous.controlledBy(old,old.controller);
        const auto receiver=bound?controller(old.midi,false):controllers_.size();
        *free=std::exchange(old,{});
        free->controller=receiver<controllers_.size()?receiver:SIZE_MAX;
        free->controllerGeneration=receiver<controllers_.size()?controllers_[receiver].generation:0;
        clock_=std::max(clock_,free->age);
        const bool wasForeign=previous.foreignTempo_[i];
        if(differentWorkspace || wasForeign){
            tempoHome_[slot].swap(warped_[slot]);
            foreignTempo_[slot]=true;
        }
        warped_[slot].swap(previous.warped_[i]);
        if(wasForeign){
            // The old receiver already has a spare of its own waveform here.
            previous.warped_[i].swap(previous.tempoHome_[i]);
            previous.foreignTempo_[i]=false;
        }else if(differentWorkspace)previous.warped_[i].swap(outgoingWorkspaces->warped_[i]);
        ++free;
    }
    const auto retainIfUsed=[&](auto &pool){
        if(!pool)return;
        const auto *id=pool.get();
        const bool sounding=std::ranges::any_of(voices_,[id](const auto &voice){
            return voice.id && voice.auditionPool==id;
        });
        const bool waiting=std::ranges::any_of(pendingAudition_,[id](const auto &claim){
            return claim.id && claim.pool==id;
        });
        if(sounding || waiting)retainedAuditionPools_[retainedAuditionPoolCount_++].swap(pool);
    };
    if(!sharePool)retainIfUsed(previous.tempoAuditionRefill_);
    for(std::size_t i=0;i<previous.retainedAuditionPoolCount_;++i)
        retainIfUsed(previous.retainedAuditionPools_[i]);
}
void SamplerInstrument::detachTempoDependants(unsigned owner) noexcept {
    for(auto remaining=tempoFollowerMask_;remaining;remaining&=remaining-1){
        const auto i=unsigned(std::countr_zero(remaining));
        if(tempoFollowers_[i].source==owner)detachTempoFollower(i);
    }
}
void SamplerInstrument::detachTempoFollower(unsigned slot) noexcept {
    const auto follow=tempoFollowers_[slot];
    tempoFollowerMask_&=~(std::uint32_t{1}<<slot);
    if(!voices_[slot].id)return;
    auto &voice=*warped_[slot];
    const auto &source=*warped_[follow.source];
    const bool copied=follow.needsFullCopy ? voice.copyExactRenderedSibling(source)
                                         : voice.followRenderedSibling(source,follow.frames);
    if(!copied){
        voices_[slot].id=0;
        resamplingError_=true;
    }
}
void SamplerInstrument::detachTempoFollowers() noexcept {
    while(tempoFollowerMask_)detachTempoFollower(std::countr_zero(tempoFollowerMask_));
}
std::uint32_t SamplerInstrument::retainedTempoLeaders(unsigned nextFrames) noexcept {
    std::uint32_t leaders=0;
    for(auto remaining=tempoFollowerMask_;remaining;remaining&=remaining-1){
        const auto i=unsigned(std::countr_zero(remaining));
        const auto &follow=tempoFollowers_[i];
        // A released owner can still supply the state after its last block.
        // Detach before moving its processor or overflowing the frame offset.
        if(!voices_[i].id || !voices_[follow.source].id ||
           follow.frames>std::numeric_limits<unsigned>::max()-nextFrames)
            detachTempoFollower(i);
        else leaders|=std::uint32_t{1}<<follow.source;
    }
    return leaders;
}
void SamplerInstrument::renderTempoBuses(float *score,float *audition,int frames,std::uint64_t scope) {
    if(frames>0){
        if(!tempoSharedBlocks_)finishColdTempoStarts();
        tempoColdRequestsThisRender_=0;
    }
    const auto samples=std::size_t(frames)*2;
    std::fill_n(score,samples,0.f);
    if(audition)std::fill_n(audition,samples,0.f);
    if(tempoSharedBlocks_){
        constexpr int blockFrames=int(std::tuple_size_v<TempoRenderBlock>/2);
        for(int offset=0;offset<frames;offset+=blockFrames){
            const auto coldGroups=std::exchange(tempoColdStartCount_,0u);
            unsigned nextGroup=0;
            const int count=std::min(blockFrames,frames-offset);
            auto retained=retainedTempoLeaders(unsigned(count));
            std::array<std::uint64_t,32> rendered{};
            for(unsigned i=0;i<settings_.tempoVoices;++i)if(auto &voice=voices_[i];voice.id){
                // Mix earlier slots while the helpers are still doing useful
                // work. Claim a cold group only when we need its first sample.
                const auto required=voice.coldStartGroup;
                while(nextGroup<required)retained|=finishColdTempoGroup(nextGroup++);
                if(!voice.id)continue;
                auto &source=*warped_[i];
                const auto state=source.renderState();
                const auto bit=std::uint32_t{1}<<i;
                auto &follower=tempoFollowers_[i];
                if(!(tempoFollowerMask_&bit) && state && !(retained&bit)){
                    for(unsigned j=0;j<i;++j){
                        if(rendered[j]!=state || !source.canFollowRenderedSibling(*warped_[j],unsigned(count)))continue;
                        follower={j,0};
                        tempoFollowerMask_|=bit;
                        break;
                    }
                }
                unsigned owner=i;
                if(tempoFollowerMask_&bit){
                    owner=follower.source;
                    if(!rendered[owner]){
                        // The owner's render failed in this same segment.
                        tempoFollowerMask_&=~bit;
                        voice.id=0;
                        resamplingError_=true;
                        continue;
                    }
                    follower.frames+=unsigned(count);
                }else{
                    // An exact root onset can also reuse its first complete spectral
                    // block. The voice keeps its own project position and synthesis lane.
                    if(count==blockFrames && nativeTempoBlock_ && source.hasReusablePrimedOnset() &&
                       source.followRenderedSibling(*nativeTempoBlock_->after,unsigned(count))){
                        tempoSharedBlocks_[i]=nativeTempoBlock_->samples;
                        nativeTempoBlockHits_.fetch_add(1,std::memory_order_relaxed);
                    }else if(!source.process(std::span(tempoSharedBlocks_[i]).first(count*2))){
                        voice.id=0;
                        resamplingError_=true;
                        continue;
                    }
                    rendered[i]=state;
                }
                auto *output=audition && voice.midi.context==scope?audition:score;
                mixTempoBlock(voice,*warped_[owner],output+offset*2,std::span(tempoSharedBlocks_[owner]).first(count*2));
            }
            // A group whose notes all ended before this block still owns a job.
            while(nextGroup<coldGroups)finishColdTempoGroup(nextGroup++);
        }
        return;
    }
    for(std::size_t i=0;i<settings_.tempoVoices;++i)if(auto &voice=voices_[i];voice.id){
        auto *output=audition && voice.midi.context==scope?audition:score;
        renderTempo(voice,*warped_[i],output,frames);
    }
}
void SamplerInstrument::render(float *output, int frames) {
    if (settings_.tempoSync) {
#ifdef CW_TEMPO_INVERSE_WORKER
        if(interleavedTempoBlocks_){
            std::fill_n(output, std::size_t(frames) * 2, 0.f);
            renderInterleavedTempo(output,frames);
            return;
        }
#endif
        renderTempoBuses(output,nullptr,frames,0);
        return;
    }
    std::fill_n(output, std::size_t(frames) * 2, 0.f);
    for (auto &v : voices_) {
        if (!v.id)
            continue;
        prefetchPosition(v.position,v.step,false);
        if(settings_.resamplingQuality){renderSinc(v,*sinc_[std::size_t(&v-voices_.data())],output,frames);continue;}
        for (int i = 0; i < frames && v.id; ++i) {
            if (v.position < first_ || v.position >= end_) {
                if (!settings_.loop) {
                    v.id = 0;
                    break;
                }
                double length = double(end_ - first_);
                auto wrapped = std::fmod(v.position - double(first_), length);
                if (wrapped < 0)
                    wrapped += length;
                v.position = double(first_) + wrapped;
            }
            auto index = std::size_t(v.position);
            auto next = index + 1 < end_ ? index + 1 : (settings_.loop ? first_ : index);
            double fraction = v.position - index;
            auto gain = voiceGain(v);
            float a,b,c,d;
            if(!sample_.readFrame(index,a,b,v.streamHint) || !sample_.readFrame(next,c,d,v.streamHint)){resamplingError_.store(true);v.id=0;break;}
            mixVoice(v,output+2*i,a+(double(c)-a)*fraction,b+(double(d)-b)*fraction,gain);
            v.position += v.step;
        }
    }
}
void SamplerInstrument::renderSinc(Voice &voice,SincVoice &sinc,float *output,int frames){
    std::array<float,512> converted{};
    for(int offset=0;offset<frames && voice.id;){
        int wanted=std::min(256,frames-offset);
        if(!settings_.loop){
            const auto available=voice.step>0?std::ceil((end_-voice.position)/voice.step):std::floor((voice.position-first_)/(-voice.step))+1;
            if(available<=0){voice.id=0;break;}
            wanted=int(std::min(double(wanted),available));
        }
        const auto generated=sinc.render(converted.data(),wanted,voice.step);
        if(generated<0){resamplingError_.store(true);voice.id=0;break;}
        for(int i=0;i<generated && voice.id;++i){const auto gain=voiceGain(voice);mixVoice(voice,output+2*(offset+i),converted[2*i],converted[2*i+1],gain);voice.position+=voice.step;}
        offset+=generated;
        if(settings_.loop){const auto length=double(end_-first_);voice.position=first_+std::fmod(std::fmod(voice.position-first_,length)+length,length);}
        else if(voice.position<first_ || voice.position>=end_)voice.id=0;
        if(generated<wanted)voice.id=0;
    }
}
std::size_t SamplerInstrument::logicalVoices() const {
    std::size_t count = 0;
    for (auto &v : voices_)
        if (v.id && !v.keyReleased && v.stage != Stage::Release)
            ++count;
    return count;
}
} // namespace cw

namespace cw {bool SamplerInstrument::isNoteHeld(std::uint64_t id) const {return id && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id && !v.keyReleased && v.stage!=Stage::Release;});}}
