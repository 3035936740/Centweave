// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "instruments/sf2/Sf2Velocity.h"
#include "core/Model.h"
#include <algorithm>
#include <cmath>
#include <fluidsynth.h>
#include <mutex>
#include <stdexcept>
extern "C" {
FLUIDSYNTH_API int cw_fluid_set_initial_sample_rate(fluid_settings_t *,double);
FLUIDSYNTH_API size_t cw_fluid_midi_state_size(void);
FLUIDSYNTH_API int cw_fluid_midi_state_valid(const void *,size_t);
FLUIDSYNTH_API int cw_fluid_read_midi_state(fluid_synth_t *,int,void *,size_t);
FLUIDSYNTH_API int cw_fluid_write_midi_state(fluid_synth_t *,int,const void *,size_t);
FLUIDSYNTH_API int cw_fluid_copy_midi_state(fluid_synth_t *,int,int);
FLUIDSYNTH_API int cw_fluid_reset_midi_state(fluid_synth_t *,int);
FLUIDSYNTH_API int cw_fluid_reset_transport_audio(fluid_synth_t *);
FLUIDSYNTH_API void cw_fluid_reset_idle_voice_gains(fluid_synth_t *);
FLUIDSYNTH_API int cw_fluid_flush_worker_events(fluid_synth_t *);
FLUIDSYNTH_API int cw_fluid_preview_channel_quantum(fluid_synth_t *,int,float *,int);
FLUIDSYNTH_API int cw_fluid_cached_frames(fluid_synth_t *);
FLUIDSYNTH_API int cw_fluid_flush_owner_events(fluid_synth_t *);
FLUIDSYNTH_API size_t cw_fluid_idle_buffers_size(void);
FLUIDSYNTH_API size_t cw_fluid_prepared_shadow_size(void);
}
namespace cw {
std::optional<unsigned> Sf2Instrument::cachedNativeFrames() const noexcept {
    const auto n=cw_fluid_cached_frames(synth_);if(n<0)return {};return unsigned(n);
}
bool Sf2Instrument::synchronizeNativeBoundary() noexcept {
    // Native render completion is reported through a return queue. Reconcile
    // those already-finished control voices before inspecting/importing DSP.
    nativeVoices();return cw_fluid_flush_owner_events(synth_)==FLUID_OK;
}
unsigned Sf2Instrument::nativeVoices() const noexcept {return unsigned(fluid_synth_get_active_voice_count(synth_));}
std::optional<unsigned> Sf2Instrument::physicalNoteLayers(std::uint64_t id,std::uint64_t instance) const noexcept {
    if(!id)return {};int channel=-1;
    for(std::size_t i=0;i<slots_.size();++i)if(slots_[i].id==id && (!instance || slots_[i].age==instance)){
        if(channel>=0)return {};channel=int(i);
    }
    if(channel<0)return {};
    std::array<fluid_voice_t *,512> voices{};unsigned n=0;fluid_synth_get_voicelist(synth_,voices.data(),int(voices.size()),-1);
    for(auto *v:voices)if(v && fluid_voice_is_playing(v) && fluid_voice_get_channel(v)==channel)++n;
    return n;
}
bool Sf2Instrument::captureNoteRecipe(std::uint64_t id,std::uint64_t instance,Sf2NoteRecipe &result) const noexcept {
    if(!id)return false;
    const Slot *found=nullptr;
    for(const auto &slot:slots_)if(slot.id==id && (!instance || slot.age==instance)){
        if(found)return false;
        found=&slot;
    }
    if(!found)return false;
    const auto &s=*found;
    result={s.id,s.age,s.key,s.onsetVelocity,s.onsetBank,s.onsetPreset,s.hz,
        s.releasing,s.noteOffSent,s.sostenuto,s.playback,s.midi};
    return true;
}
bool Sf2Instrument::silentReleasedNoteState(std::uint64_t id) const noexcept {
    if(!id || restoreStaged_ || restoreFadeOffset_<64 || cachedNativeFrames()!=0)return false;
    const Slot *found=nullptr;
    for(const auto &slot:slots_)if(slot.id==id){if(found)return false;found=&slot;}
    if(found && (!found->releasing || !found->noteOffSent || physicalNoteLayers(id,found->age)!=0))return false;
    // Channel 255 is reserved for controller state and never owns synthesis
    // voices. The audited preview checks *all* native overflow owners without
    // rendering any DSP on this empty channel or allocating memory.
    std::array<float,128> empty{};
    return cw_fluid_preview_channel_quantum(synth_,255,empty.data(),64)==FLUID_OK;
}
bool Sf2Instrument::previewNoteQuantum(std::uint64_t id,std::span<float,128> output,std::uint64_t instance) noexcept {
    if(!id)return false;
    int channel=-1;
    for(std::size_t i=0;i<slots_.size();++i)if(slots_[i].id==id && (!instance || slots_[i].age==instance)){
        if(channel>=0)return false;
        channel=int(i);
    }
    if(channel<0)return false;
    nativeVoices();
    if(cw_fluid_flush_worker_events(synth_)!=FLUID_OK)return false;
    return cw_fluid_preview_channel_quantum(synth_,channel,output.data(),64)==FLUID_OK;
}
Sf2Instrument::Sf2Instrument(const std::filesystem::path &path, double sampleRate, int bank,
                             int preset,const Sf2ToneSettings &tone)
    : sampleRate_(sampleRate),tone_(tone),defaultBank_(bank),defaultProgram_(preset) {
    validateSf2Tone(tone_);
    if(bank<0 || bank>16383 || preset<0 || preset>127)throw std::invalid_argument("Invalid SF2 bank/program");
    if (!std::filesystem::is_regular_file(path))
        throw std::runtime_error("SoundFont missing: " + path.string() +
                                 ". Locate the file or repair resources.");
    assetIdentity_=identifySf2Asset(path);
    settings_ = new_fluid_settings();
    if (!settings_)
        throw std::runtime_error("Cannot create FluidSynth settings");
    if (cw_fluid_set_initial_sample_rate(settings_, sampleRate) != FLUID_OK) {
        delete_fluid_settings(settings_);
        settings_ = nullptr;
        throw std::runtime_error("Cannot set SoundFont sample rate");
    }
    fluid_settings_setint(settings_, "synth.midi-channels", 256);
    fluid_settings_setstr(settings_, "synth.midi-bank-select", "mma");
    fluid_settings_setint(settings_, "synth.polyphony", 512);
    fluid_settings_setint(settings_, "synth.cpu-cores", 1);
    fluid_settings_setint(settings_, "synth.threadsafe-api", 0);
    fluid_settings_setint(settings_, "synth.dynamic-sample-loading", 0);
    fluid_settings_setint(settings_, "synth.reverb.active", tone_.values[Sf2ToneSettings::reverb]>0);
    fluid_settings_setint(settings_, "synth.chorus.active", tone_.values[Sf2ToneSettings::chorus]>0);
    fluid_settings_setint(settings_, "synth.min-note-length", 0);
    fluid_settings_setnum(settings_, "synth.gain", .5);
    // The bundled FluidSynth marks global initialization as started before
    // populating the default modulators. Only the first constructor must
    // finish before concurrent project and audition instances can proceed.
    static std::once_flag firstSynth;
    bool first = false;
    std::call_once(firstSynth, [&] {
        first = true;
        synth_ = new_fluid_synth(settings_);
    });
    if (!first) synth_ = new_fluid_synth(settings_);
    if (!synth_) {
        delete_fluid_settings(settings_);
        settings_ = nullptr;
        throw std::runtime_error("Cannot create FluidSynth");
    }
    const int sf = loadSf2Asset(synth_,settings_,assetIdentity_);
    if (sf < 0) {
        deleteSf2Synth(synth_);
        delete_fluid_settings(settings_);
        synth_ = nullptr;
        settings_ = nullptr;
        throw std::runtime_error("Invalid SoundFont: " + path.string());
    }
    try {
    if(!matchesSf2Asset(path,assetIdentity_))throw std::runtime_error("SoundFont contents changed during loading; retry with a stable file");
    soundFontId_=sf;
    auto *font=fluid_synth_get_sfont_by_id(synth_,sf);fluid_sfont_iteration_start(font);
    while(auto *entry=fluid_sfont_iteration_next(font))presets_.emplace_back(fluid_preset_get_banknum(entry),fluid_preset_get_num(entry));
    std::sort(presets_.begin(),presets_.end());presets_.erase(std::unique(presets_.begin(),presets_.end()),presets_.end());
    for (int channel = 0; channel < 256; ++channel) {
        fluid_synth_set_channel_type(synth_, channel, CHANNEL_TYPE_MELODIC);
        if (fluid_synth_program_select(synth_, channel, sf, bank, preset) != FLUID_OK) {
            throw std::runtime_error("SoundFont bank/preset unavailable");
        }
    }
    const MidiControlAddress initial{0,0};if(!beginMidiControls(initial))throw std::runtime_error("SF2 default control state failed");defaultMidiState_=midiControlState(initial);retargetScratch_=defaultMidiState_;endMidiControls(initial);
    restoreRollbackScratch_.resize(cw_fluid_idle_buffers_size());
    restorePending_.resize(128);
    restoreControlBytes_.resize(128*retargetScratch_.size());
    restoreShadowStride_=cw_fluid_prepared_shadow_size();restoreShadowScratch_.resize(128*restoreShadowStride_);
    restoreGateEdits_.resize(128);restoreTailEdits_.resize(128);restoreTailBytes_.resize(128*retargetScratch_.size());
    } catch(...) {deleteSf2Synth(synth_);delete_fluid_settings(settings_);synth_=nullptr;settings_=nullptr;throw;}
}
namespace {
    constexpr std::array generators{GEN_VOLENVATTACK,GEN_VOLENVDECAY,GEN_VOLENVSUSTAIN,GEN_VOLENVRELEASE,
        GEN_VIBLFODELAY,GEN_VIBLFOTOPITCH,GEN_VIBLFOFREQ,GEN_FILTERFC,GEN_FILTERQ,GEN_REVERBSEND,GEN_CHORUSSEND};
    constexpr std::array multiplier{1.,1.,-10.,1.,1.,1.,1.,1.,10.,10.,10.};
    static_assert(generators.size()==sf2ToneControls.size() && generators.size()==multiplier.size());
}
void Sf2Instrument::requestTone(const Sf2ToneSettings &tone) noexcept {
    // One control-thread writer. The audio thread never waits for a gesture.
    static_assert(std::atomic<double>::is_always_lock_free);
    ++toneRevision_;
    for(std::size_t i=0;i<requestedTone_.size();++i)requestedTone_[i]=tone.values[i];
    ++toneRevision_;
}
void Sf2Instrument::consumeTone() noexcept {
    const auto revision=toneRevision_.load();
    if(revision==appliedToneRevision_ || (revision&1))return;
    Sf2ToneSettings next;
    for(std::size_t i=0;i<requestedTone_.size();++i)next.values[i]=requestedTone_[i].load();
    if(toneRevision_.load()!=revision)return;
    appliedToneRevision_=revision;
    for(auto i:{Sf2ToneSettings::reverb,Sf2ToneSettings::chorus}) {
        const bool enabled=next.values[i]>0;
        if(enabled!=(tone_.values[i]>0)) {
            if(i==Sf2ToneSettings::reverb)fluid_synth_reverb_on(synth_,-1,enabled);
            else fluid_synth_chorus_on(synth_,-1,enabled);
        }
    }
    // Read the unmodified controller offset even when restoring a knob to
    // zero. Repeated live changes must not accumulate on held notes.
    for(std::size_t i=0;i<generators.size();++i) {
        if(tone_.values[i]==next.values[i])continue;
        for(std::size_t ch=0;ch<slots_.size();++ch) {
            const auto &slot=slots_[ch];
            if(!slot.id || slot.generation!=controllers_[slot.state].generation)continue;
            const float base=fluid_synth_get_gen(synth_,128+int(slot.state),generators[i]);
            fluid_synth_set_gen(synth_,int(ch),generators[i],base+float(next.values[i]*multiplier[i]));
        }
    }
    tone_=next;
}
void Sf2Instrument::applyTone(int channel,int baseline) noexcept {
    for(std::size_t i=0;i<generators.size();++i) {
        if(tone_.values[i]==0)continue;
        const auto gen=generators[i];
        const float target=fluid_synth_get_gen(synth_,baseline<0?channel:baseline,gen)+float(tone_.values[i]*multiplier[i]);
        if(fluid_synth_get_gen(synth_,channel,gen)!=target)fluid_synth_set_gen(synth_,channel,gen,target);
    }
}
Sf2Instrument::~Sf2Instrument() {
    if (synth_)
        deleteSf2Synth(synth_);
    if (settings_)
        delete_fluid_settings(settings_);
}
void Sf2Instrument::refreshSlots() {
    // Only released notes can be reclaimed. Avoid a full FluidSynth voice
    // scan for each member of a chord when nothing has been released.
    if(std::none_of(slots_.begin(),slots_.end(),[](const Slot &s){return s.id && s.releasing;}))return;
    std::array<fluid_voice_t *, 512> voices{};
    std::array<bool, 128> active{};
    fluid_synth_get_voicelist(synth_, voices.data(), int(voices.size()), -1);
    // get_voicelist(-1) returns only playing voices, densely packed,
    // with a null terminator unless all 512 entries are in use.
    for (auto *v : voices) {
        if (!v) break;
        const auto c=fluid_voice_get_channel(v);
        if (c >= 0 && c < 128) active[size_t(c)] = true;
    }
    for (size_t c = 0; c < 128; ++c)
        if (slots_[c].id && slots_[c].releasing && !active[c])
            slots_[c] = {};
}
bool Sf2Instrument::noteOn(std::uint64_t id, double hz, double velocity) {
    return noteOnWithMidi(id,hz,velocity,{});
}
std::size_t Sf2Instrument::controller(MidiControlAddress address,bool create) {
    if(address.channel>15)return controllers_.size();
    for(std::size_t i=0;i<controllers_.size();++i)if(controllers_[i].active && controllers_[i].address==address)return i;
    if(create)for(std::size_t i=0;i<controllers_.size();++i)if(!controllers_[i].active){
        cw_fluid_reset_midi_state(synth_,128+int(i));
        if(fluid_synth_program_select(synth_,128+int(i),soundFontId_,defaultBank_,defaultProgram_)!=FLUID_OK){controllerError_=true;return controllers_.size();}
        controllers_[i]={address,++controllerGeneration_,true,defaultBank_,defaultProgram_};return i;
    }
    return controllers_.size();
}
bool Sf2Instrument::beginMidiControls(MidiControlAddress address) {
    const auto state=controller(address,true);
    if(state==controllers_.size()){controllerError_=true;return false;}
    return true;
}
bool Sf2Instrument::hasPreset(int bank,int program) const {
    return std::binary_search(presets_.begin(),presets_.end(),std::pair{bank,program});
}
bool Sf2Instrument::hasMidiProgram(MidiControlAddress address,unsigned program) const {
    if(address.channel>15 || program>127)return false;
    int bank=defaultBank_,font=0,current=0;
    for(std::size_t i=0;i<controllers_.size();++i)
        if(controllers_[i].active && controllers_[i].address==address){
            if(fluid_synth_get_program(synth_,128+int(i),&font,&bank,&current)!=FLUID_OK)return false;
            break;
        }
    return hasPreset(bank,int(program));
}
bool Sf2Instrument::programChange(MidiControlAddress address,unsigned program) {
    if(address.channel>15 || program>127){controllerError_=true;return false;}
    const auto existing=controller(address,false);int bank=defaultBank_,font=0,oldProgram=0;
    if(existing<controllers_.size())fluid_synth_get_program(synth_,128+int(existing),&font,&bank,&oldProgram);
    // Exact lookup: never accept FluidSynth's automatic piano/bank fallback.
    // The built-in default loader caches presets and dynamic samples are off.
    if(!hasPreset(bank,int(program))){controllerError_=true;return false;}
    if(!beginMidiControls(address))return false;
    const auto state=controller(address,false);
    if(fluid_synth_program_select(synth_,128+int(state),soundFontId_,bank,int(program))!=FLUID_OK){controllerError_=true;return false;}
    controllers_[state].bank=bank;controllers_[state].program=int(program);
    // Sounding slots keep their own presets; only future notes copy this choice.
    return true;
}
bool Sf2Instrument::inheritAuditionPrograms(const Sf2Instrument &previous) noexcept {
    // A project preset edit takes precedence over the prior live selection.
    if(defaultBank_!=previous.defaultBank_ || defaultProgram_!=previous.defaultProgram_)return true;
    for(std::size_t index=0;index<previous.controllers_.size();++index){
        const auto &old=previous.controllers_[index];
        if(!old.active || old.address.context!=0)continue;
        const auto oldChannel=128+int(index);
        int font=0,pendingBank=0,program=0,bankMsb=0,bankLsb=0;
        if(fluid_synth_get_program(previous.synth_,oldChannel,&font,&pendingBank,&program)!=FLUID_OK ||
           fluid_synth_get_cc(previous.synth_,oldChannel,0,&bankMsb)!=FLUID_OK ||
           fluid_synth_get_cc(previous.synth_,oldChannel,32,&bankLsb)!=FLUID_OK)
            return false;
        if(old.bank==defaultBank_ && old.program==defaultProgram_ && pendingBank==old.bank &&
           !bankMsb && !bankLsb)continue;
        if(!beginMidiControls(old.address))return false;
        const auto next=controller(old.address,false);
        const auto channel=128+int(next);
        if(hasPreset(old.bank,old.program)){
            if(fluid_synth_program_select(synth_,channel,soundFontId_,old.bank,old.program)!=FLUID_OK)
                return false;
            controllers_[next].bank=old.bank;
            controllers_[next].program=old.program;
        }
        // Preserve the controller bytes as well as the effective and pending
        // selections. SoundFont modulators can read CC0 and CC32 independently.
        if(fluid_synth_cc(synth_,channel,0,bankMsb)!=FLUID_OK ||
           fluid_synth_cc(synth_,channel,32,bankLsb)!=FLUID_OK ||
           fluid_synth_bank_select(synth_,channel,pendingBank)!=FLUID_OK)return false;
    }
    return true;
}
bool Sf2Instrument::inheritAuditionControls(const Sf2Instrument &previous) noexcept {
    const bool presetChanged=defaultBank_!=previous.defaultBank_ || defaultProgram_!=previous.defaultProgram_;
    auto bytes=std::span(retargetScratch_).subspan(12);
    for(std::size_t index=0;index<previous.controllers_.size();++index){
        const auto &old=previous.controllers_[index];
        if(!old.active || old.address.context!=0)continue;
        if(!beginMidiControls(old.address))return false;
        const auto next=controller(old.address,false);
        const auto channel=128+int(next);
        if(cw_fluid_read_midi_state(previous.synth_,128+int(index),bytes.data(),bytes.size())!=FLUID_OK ||
           cw_fluid_write_midi_state(synth_,channel,bytes.data(),bytes.size())!=FLUID_OK)return false;
        auto &context=controllers_[next];
        context.masterPressure=old.masterPressure;
        context.masterBrightness=old.masterBrightness;
        context.pressureReset=old.pressureReset;
        context.brightnessReset=old.brightnessReset;
        // An explicit project preset edit replaces both the selected preset
        // and any unfinished Bank Select, but keeps the other controllers.
        if(presetChanged && (fluid_synth_cc(synth_,channel,0,0)!=FLUID_OK ||
           fluid_synth_cc(synth_,channel,32,0)!=FLUID_OK ||
           fluid_synth_bank_select(synth_,channel,defaultBank_)!=FLUID_OK))return false;
    }
    return inheritAuditionPrograms(previous);
}
bool Sf2Instrument::canStageAuditionNotes(std::size_t count) noexcept {
    if(!count)return true;
    refreshSlots();
    return std::size_t(std::count_if(slots_.begin(),slots_.end(),[](const auto &slot){return !slot.id;}))>=count;
}
bool Sf2Instrument::restoreAuditionNote(const Sf2Instrument &previous,std::uint64_t id,double hz,double velocity,
                                       MidiControlAddress address) {
    Sf2NoteRecipe recipe{};
    if(previous.captureNoteRecipe(id,0,recipe) && !recipe.noteOffSent){
        std::optional<MidiProgramSelection> program;
        if(defaultBank_==previous.defaultBank_ && defaultProgram_==previous.defaultProgram_ &&
           hasPreset(recipe.bank,recipe.preset))program=MidiProgramSelection{unsigned(recipe.bank),unsigned(recipe.preset)};
        // A bend retunes the sounding sample; it does not select a new SF2 zone.
        return startNote(id,hz,velocity,address,program,recipe.key);
    }
    return noteOnWithMidi(id,hz,velocity,address);
}
bool Sf2Instrument::controlChange(MidiControlAddress address,unsigned cc,unsigned value) {
    return controlChangeImpl(address,cc,value,false);
}
bool Sf2Instrument::controlChangeAt(MidiControlAddress address,unsigned cc,unsigned value,std::int64_t frame) {
    if(!controlChangeImpl(address,cc,value,true))return false;
    const auto i=controller(address,false);if(i<controllers_.size()){if(cc==121)controllers_[i].pressureReset=frame;if(cc==74)controllers_[i].brightnessReset=frame;}return true;
}
void Sf2Instrument::setMidiExpressionResets(MidiControlAddress address,std::int64_t pressure,std::int64_t brightness){
    const auto i=controller(address,false);if(i<controllers_.size()){controllers_[i].pressureReset=pressure;controllers_[i].brightnessReset=brightness;}
}
bool Sf2Instrument::controlChangeImpl(MidiControlAddress address,unsigned cc,unsigned value,bool preserveAuthored) {
    if(!supportsMidiController(cc) || value>127 || address.channel>15){controllerError_=true;return false;}
    // RPN tuning-table selection allocates inside FluidSynth and is not represented
    // by our pointer-free snapshots. Reject the selection before touching any state.
    if(cc==100 || cc==101){
        int msb=127,lsb=127;const auto existing=controller(address,false);
        if(existing<controllers_.size()){
            fluid_synth_get_cc(synth_,128+int(existing),101,&msb);
            fluid_synth_get_cc(synth_,128+int(existing),100,&lsb);
        }
        if(cc==101)msb=int(value);else lsb=int(value);
        if(msb==0 && (lsb==3 || lsb==4)){controllerError_=true;return false;}
    }
    if(!beginMidiControls(address))return false;
    const auto state=controller(address,false);
    if(cc==121){auto &c=controllers_[state];if(c.masterPressure>=0)c.masterPressure=0;if(c.masterBrightness>=0)c.masterBrightness=64;}
    int oldSostenuto=0;fluid_synth_get_cc(synth_,128+int(state),66,&oldSostenuto);
    if(fluid_synth_cc(synth_,128+int(state),int(cc),int(value))!=FLUID_OK){controllerError_=true;return false;}
    for(std::size_t i=0;i<slots_.size();++i){auto &slot=slots_[i];
        if(!slot.id || slot.state!=state || slot.generation!=controllers_[state].generation)continue;
        // FluidSynth assigns a voice to one exclusive hold-pedal status. The host
        // owns both holds so lifting either pedal cannot cut the other one's notes.
        if(cc==66){if(value<64)slot.sostenuto=false;else if(oldSostenuto<64 && !slot.releasing)slot.sostenuto=true;}
        if(cc==121)slot.sostenuto=false;
        if(cc==74){slot.brightness=-1;if(!preserveAuthored || slot.brightnessFrame==INT64_MAX)slot.authoredBrightness=-1;}
        if(cc==121){slot.pressure=-1;if(!preserveAuthored || slot.pressureFrame==INT64_MAX)slot.authoredPressure=-1;}
        if(cc!=64 && cc!=66 && cc!=123 && fluid_synth_cc(synth_,int(i),int(cc),int(value))!=FLUID_OK){controllerError_=true;return false;}
        if(cc==120){slot={};continue;}
        if(cc==123)slot.releasing=true;
        if(cc==64 || cc==66 || cc==121 || cc==123)releaseIfUnheld(i);
        // RPN/NRPN and CC121 use the same generators as continuous tuning.
        // The shadow channel contains only their offsets, never the note's Hz.
        if((cc==74 || cc==121) && controllers_[state].masterPressure>=0){slot.pressure=combineExpression(slot.pressure,controllers_[state].masterPressure,false);if(fluid_synth_channel_pressure(synth_,int(i),slot.pressure)!=FLUID_OK){controllerError_=true;return false;}}
        if((cc==74 || cc==121) && controllers_[state].masterBrightness>=0){slot.brightness=combineExpression(cc==121?(slot.brightnessFrame>=controllers_[state].brightnessReset?slot.authoredBrightness:-1):slot.brightness,controllers_[state].masterBrightness,true);if(fluid_synth_cc(synth_,int(i),74,slot.brightness)!=FLUID_OK){controllerError_=true;return false;}}
        applyTone(int(i),128+int(state));
        if(slot.noteVolume!=1.)applyNoteVolume(i);
        if(slot.notePan!=0.)applyNotePan(i);
        applyPitch(i);
    }
    return true;
}
void Sf2Instrument::endMidiControls(MidiControlAddress address) {
    const auto state=controller(address,false);if(state==controllers_.size())return;
    for(std::size_t i=0;i<slots_.size();++i){auto &slot=slots_[i];
        if(slot.id && slot.state==state && slot.generation==controllers_[state].generation){
            fluid_synth_cc(synth_,int(i),64,0);fluid_synth_cc(synth_,int(i),66,0);
            fluid_synth_all_notes_off(synth_,int(i));slot.releasing=true;slot.noteOffSent=true;slot.sostenuto=false;
        }
    }
    controllers_[state].active=false;
}
void Sf2Instrument::clearMidiControls(bool playbackOnly) {
    for(auto &state:controllers_)if(state.active && (!playbackOnly || state.address.context))endMidiControls(state.address);
    controllerError_=false;
}
std::vector<std::uint8_t> Sf2Instrument::midiControlState(MidiControlAddress address) const {
    for(std::size_t i=0;i<controllers_.size();++i)if(controllers_[i].active && controllers_[i].address==address){
        // Internal, pointer-free envelope v1: active preset plus pending bank.
        // Not a persistent project/plugin state format. Old raw-only blobs fail closed.
        constexpr std::size_t header=12;std::vector<std::uint8_t> result(header+cw_fluid_midi_state_size());
        result[0]='C';result[1]='W';result[2]='S';result[3]='P';result[4]=1;
        const auto &state=controllers_[i];result[5]=std::uint8_t(state.masterPressure+1);result[9]=std::uint8_t(state.masterBrightness+1);if(result[5] || result[9])result[4]=2;int font=0,pending=0,program=0;fluid_synth_get_program(synth_,128+int(i),&font,&pending,&program);
        result[6]=std::uint8_t(state.bank);result[7]=std::uint8_t(state.bank>>8);result[8]=std::uint8_t(state.program);result[10]=std::uint8_t(pending);result[11]=std::uint8_t(pending>>8);
        if(cw_fluid_read_midi_state(synth_,128+int(i),result.data()+header,result.size()-header)!=FLUID_OK)throw std::runtime_error("SF2 controller snapshot failed");
        return result;
    }
    throw std::runtime_error("SF2 controller context not active");
}
bool Sf2Instrument::restoreMidiControlState(MidiControlAddress address,std::span<const std::uint8_t> bytes) {
    constexpr std::size_t header=12;
    if(address.channel>15 || !validControlState(bytes)){controllerError_=true;return false;}
    const int bank=int(bytes[6])+(int(bytes[7])<<8),program=bytes[8],pending=int(bytes[10])+(int(bytes[11])<<8);
    if(bank>16383 || program>127 || pending>16383 || !hasPreset(bank,program) || cw_fluid_midi_state_valid(bytes.data()+header,bytes.size()-header)!=FLUID_OK){controllerError_=true;return false;}
    endMidiControls(address);if(!beginMidiControls(address))return false;
    const auto state=controller(address,false);const auto channel=128+int(state);
    if(fluid_synth_program_select(synth_,channel,soundFontId_,bank,program)!=FLUID_OK || cw_fluid_write_midi_state(synth_,channel,bytes.data()+header,bytes.size()-header)!=FLUID_OK || fluid_synth_bank_select(synth_,channel,pending)!=FLUID_OK){controllerError_=true;return false;}
    controllers_[state].bank=bank;controllers_[state].program=program;controllers_[state].masterPressure=int(bytes[5])-1;controllers_[state].masterBrightness=int(bytes[9])-1;return true;
}
std::pair<float,float> Sf2Instrument::pitchGenerators(fluid_synth_t *synth,const Slot &slot,double hz) noexcept {
    const double cents=1200*std::log2(hz/standardHz(slot.key));
    const double coarse=std::clamp(std::round(cents/100),-120.,120.);
    const auto shadow=128+int(slot.state);
    return {float(coarse+fluid_synth_get_gen(synth,shadow,GEN_COARSETUNE)),
            float(cents-coarse*100+fluid_synth_get_gen(synth,shadow,GEN_FINETUNE))};
}
static void setVoicePitch(fluid_synth_t *synth,int channel,std::pair<float,float> pitch,bool idle) {
    // Writes scan the whole voice pool. On a silent channel the copied
    // generators are already authoritative. Always update held voices:
    // a copied controller baseline can differ from their actual pitch.
    const auto [coarse,fine]=pitch;
    if(!idle || fluid_synth_get_gen(synth,channel,GEN_COARSETUNE)!=coarse)
        fluid_synth_set_gen(synth,channel,GEN_COARSETUNE,coarse);
    if(!idle || fluid_synth_get_gen(synth,channel,GEN_FINETUNE)!=fine)
        fluid_synth_set_gen(synth,channel,GEN_FINETUNE,fine);
}
void Sf2Instrument::applyPitch(std::size_t channel) {
    setVoicePitch(synth_,int(channel),pitchGenerators(synth_,slots_[channel],slots_[channel].hz),false);
}
void Sf2Instrument::releaseIfUnheld(std::size_t channel) {
    auto &slot=slots_[channel];
    if(!slot.id || !slot.releasing || slot.noteOffSent)return;
    int sustain=0;fluid_synth_get_cc(synth_,128+int(slot.state),64,&sustain);
    if(sustain>=64 || slot.sostenuto)return;
    fluid_synth_noteoff(synth_,int(channel),slot.key);slot.noteOffSent=true;
}
bool Sf2Instrument::noteOnWithMidi(std::uint64_t id,double hz,double velocity,MidiControlAddress address) {
    return startNote(id,hz,velocity,address,{});
}
bool Sf2Instrument::startNote(std::uint64_t id,double hz,double velocity,MidiControlAddress address,
                             std::optional<MidiProgramSelection> selected,std::optional<int> onsetKey) {
    consumeTone();
    if(selected && (selected->bank>16383 || selected->program>127 || !hasPreset(int(selected->bank),int(selected->program)))){controllerError_=true;return false;}

    if (id == 0 || !std::isfinite(velocity) || velocity <= 0 || velocity > 1 ||
        !std::isfinite(hz) || hz <= 0 || hz >= sampleRate_ * .5) {
        ++rejected_;
        return false;
    }
    const double midi = 69 + 12 * std::log2(hz / 440.0);
    // Preserve key-region semantics; do not silently extrapolate beyond SF2's MIDI map.
    if (!onsetKey && (midi < 0 || midi > 127)) {
        ++rejected_;
        return false;
    }
    if(!beginMidiControls(address))return false;
    const auto state=controller(address,false);
    refreshSlots();
    size_t channel = 128;
    for (size_t c = 0; c < 128; ++c)
        if (!slots_[c].id) {
            channel = c;
            break;
        }
    const bool idle=channel!=128;
    if (!idle) {
        channel = 0;
        for (size_t c = 1; c < 128; ++c)
            if ((slots_[c].releasing && !slots_[channel].releasing) ||
                (slots_[c].releasing == slots_[channel].releasing &&
                 slots_[c].age < slots_[channel].age))
                channel = c;
        fluid_synth_all_sounds_off(synth_, int(channel));
        ++stolen_;
    }
    const int key = onsetKey?*onsetKey:int(std::round(midi));
    const auto &source=controllers_[state];
    if(fluid_synth_program_select(synth_,int(channel),soundFontId_,selected?int(selected->bank):source.bank,selected?int(selected->program):source.program)!=FLUID_OK || cw_fluid_copy_midi_state(synth_,int(channel),128+int(state))!=FLUID_OK){controllerError_=true;return false;}
    // Holds are managed by releaseIfUnheld; copied pedal bytes must not make
    // FluidSynth re-interpret Note Off using its mutually exclusive statuses.
    // A redundant pedal-up only scans the voice pool on an idle channel.
    // Still clear nonzero controller bytes and always flush a stolen slot.
    for(const int cc:{64,66}){
        int value=0;
        if(!idle || fluid_synth_get_cc(synth_,int(channel),cc,&value)!=FLUID_OK || value!=0)
            fluid_synth_cc(synth_,int(channel),cc,0);
    }
    applyTone(int(channel));
    slots_[channel]={id,++clock_,key,false,state,controllers_[state].generation,hz};
    slots_[channel].midi=address;
    slots_[channel].pressure=combineExpression(-1,source.masterPressure,false);slots_[channel].brightness=combineExpression(-1,source.masterBrightness,true);
    if((slots_[channel].pressure>=0 && fluid_synth_channel_pressure(synth_,int(channel),slots_[channel].pressure)!=FLUID_OK) ||
       (slots_[channel].brightness>=0 && fluid_synth_cc(synth_,int(channel),74,slots_[channel].brightness)!=FLUID_OK)){slots_[channel]={};controllerError_=true;return false;}
    setVoicePitch(synth_,int(channel),pitchGenerators(synth_,slots_[channel],hz),idle);
    const int vel = sf2OnsetVelocity(velocity);
    slots_[channel].onsetVelocity=vel;
    slots_[channel].onsetBank=selected?int(selected->bank):source.bank;
    slots_[channel].onsetPreset=selected?int(selected->program):source.program;
    slots_[channel].onsetCoarse=fluid_synth_get_gen(synth_,int(channel),GEN_COARSETUNE);
    slots_[channel].onsetFine=fluid_synth_get_gen(synth_,int(channel),GEN_FINETUNE);
    if (fluid_synth_noteon(synth_, int(channel), key, vel) != FLUID_OK) {
        slots_[channel] = {};
        ++rejected_;
        return false;
    }
    std::array<fluid_voice_t *,512> onsetVoices{};
    fluid_synth_get_voicelist(synth_,onsetVoices.data(),int(onsetVoices.size()),-1);
    for(auto *v:onsetVoices){
        if(!v)break;
        if(fluid_voice_get_channel(v)==int(channel))++slots_[channel].onsetVoiceCount;
    }
    return true;
}
PitchRetargetReadiness Sf2Instrument::midiPitchRetargetReadiness(std::uint64_t id,double hz) const {
    for(const auto &slot:slots_)if(id && slot.id==id && !slot.noteOffSent){
        if(!std::isfinite(hz) || hz<=0 || hz>=sampleRate_/2 || std::abs(1200*std::log2(hz/standardHz(slot.key)))>12000)return PitchRetargetReadiness::Unsupported;
        return PitchRetargetReadiness::Ready;
    }
    return PitchRetargetReadiness::Inactive;
}
NoteReadiness Sf2Instrument::prepareMidiVoiceEdits(std::span<const MidiVoiceEdit> edits) const {
    for(const auto &e:edits){if(!e.after.active)continue;if(!e.preserve)return NoteReadiness::Failed;
        bool found=false;for(const auto &slot:slots_)if(slot.id==e.id && !slot.noteOffSent){
            found=true;if(e.velocityChanged && sf2OnsetVelocity(e.velocity)!=slot.onsetVelocity)return NoteReadiness::Failed;
        }
        if(!found){if(!e.before.active || e.velocityChanged)return NoteReadiness::Failed;continue;}
        if(e.pitch && midiPitchRetargetReadiness(e.id,e.hz)==PitchRetargetReadiness::Unsupported)return NoteReadiness::Failed;
    }return NoteReadiness::Ready;
}
void Sf2Instrument::applyMidiVoiceEdits(std::span<const MidiVoiceEdit> edits){
    for(const auto &e:edits)for(std::size_t i=0;i<slots_.size();++i){auto &slot=slots_[i];if(slot.id!=e.id || slot.noteOffSent)continue;
        if(e.after.killed){fluid_synth_all_sounds_off(synth_,int(i));slot={};}
        else if(!e.after.active){slot.releasing=true;slot.sostenuto=false;fluid_synth_cc(synth_,int(i),64,0);fluid_synth_cc(synth_,int(i),66,0);fluid_synth_noteoff(synth_,int(i),slot.key);slot.noteOffSent=true;}
        else {const auto state=controller(e.address,false);if(state==controllers_.size()){controllerError_=true;continue;}slot.state=state;slot.generation=controllers_[state].generation;slot.midi=e.address;slot.playback=e.playback;slot.releasing=e.after.released;slot.sostenuto=e.after.sostenuto;if(e.pan)slot.notePan=*e.pan;if(e.pitch)setPitch(e.id,e.hz);retargetSlotFromController(i);releaseIfUnheld(i);}
    }
}
void Sf2Instrument::setPitch(std::uint64_t id, double hz) {
    if (!std::isfinite(hz) || hz <= 0 || hz >= sampleRate_ / 2) return;
    for (std::size_t c = 0; c < slots_.size(); ++c) if (slots_[c].id == id && !slots_[c].noteOffSent) {
        slots_[c].hz=hz;applyPitch(c);
    }
}
void Sf2Instrument::noteOff(std::uint64_t id) {
    for (size_t c = 0; c < 128; ++c)
        if (slots_[c].id == id && !slots_[c].releasing) {
            slots_[c].releasing = true;
            releaseIfUnheld(c);
        }
}
bool Sf2Instrument::restoreMidiNoteState(std::uint64_t id,bool released,bool sostenuto) {
    std::size_t newest=slots_.size();
    for(std::size_t i=0;i<slots_.size();++i){
        const auto &slot=slots_[i];
        if(id && slot.id==id && !slot.noteOffSent &&
           (newest==slots_.size() || slot.age>slots_[newest].age))
            newest=i;
    }
    if(newest==slots_.size())return false;
    auto &slot=slots_[newest];
    int pedal=0;
    fluid_synth_get_cc(synth_,128+int(slot.state),66,&pedal);
    slot.sostenuto=sostenuto && pedal>=64;
    if(released){
        slot.releasing=true;
        releaseIfUnheld(newest);
    }
    return true;
}
bool Sf2Instrument::setPlaybackMasterExpression(MidiControlAddress address,double value,bool brightness){
    if(address.channel>15 || !std::isfinite(value) || value<0 || value>1)return false;
    const auto state=controller(address,false);if(state==controllers_.size())return false;
    (brightness?controllers_[state].masterBrightness:controllers_[state].masterPressure)=int(std::lround(value*127));
    for(std::size_t i=0;i<slots_.size();++i)if(slots_[i].id && !slots_[i].noteOffSent && slots_[i].state==state && slots_[i].generation==controllers_[state].generation)retargetSlotFromController(i);
    return !controllerError_;
}
bool Sf2Instrument::setPressure(std::uint64_t id,double value) {
    if(!id || !std::isfinite(value) || value<0 || value>1)return false;
    for(std::size_t c=0;c<slots_.size();++c)if(slots_[c].id==id && !slots_[c].noteOffSent)
        {slots_[c].authoredPressure=int(std::lround(value*127));slots_[c].pressure=combineExpression(slots_[c].authoredPressure,controllers_[slots_[c].state].masterPressure,false);slots_[c].pressureFrame=INT64_MAX;return fluid_synth_channel_pressure(synth_,int(c),slots_[c].pressure)==FLUID_OK;}
    return false;
}
bool Sf2Instrument::setBrightness(std::uint64_t id,double value) {
    if(!id || !std::isfinite(value) || value<0 || value>1)return false;
    for(std::size_t c=0;c<slots_.size();++c)if(slots_[c].id==id && !slots_[c].noteOffSent)
        {slots_[c].authoredBrightness=int(std::lround(value*127));slots_[c].brightness=combineExpression(slots_[c].authoredBrightness,controllers_[slots_[c].state].masterBrightness,true);slots_[c].brightnessFrame=INT64_MAX;return fluid_synth_cc(synth_,int(c),74,slots_[c].brightness)==FLUID_OK;}
    return false;
}
void Sf2Instrument::applyNoteVolume(std::size_t index) noexcept {
    const auto &slot=slots_[index];
    const float shadow=fluid_synth_get_gen(synth_,128+int(slot.state),GEN_ATTENUATION);
    const float offset=float(-200.*std::log10(std::max(0.000001,slot.noteVolume)));
    if(fluid_synth_get_gen(synth_,int(index),GEN_ATTENUATION)!=shadow+offset)
        fluid_synth_set_gen(synth_,int(index),GEN_ATTENUATION,shadow+offset);
}
void Sf2Instrument::setNoteVolume(std::uint64_t id,double value){
    for(std::size_t i=0;i<slots_.size();++i)if(slots_[i].id==id){slots_[i].noteVolume=value;applyNoteVolume(i);}
}
void Sf2Instrument::applyNotePan(std::size_t index) noexcept {
    const auto &slot = slots_[index];
    const float base = fluid_synth_get_gen(synth_, 128 + int(slot.state), GEN_CUSTOM_BALANCE);
    const double amount = std::abs(slot.notePan);
    // An endpoint mutes the opposite side even if the preset or MIDI sets its own balance.
    const float pan = amount >= 1. ? float(std::copysign(4096., slot.notePan))
        : fluid_synth_get_gen(synth_, 128 + int(slot.state), GEN_PAN);
    const float balance = amount >= 1. ? float(std::copysign(4096., slot.notePan))
        : base + float(std::copysign(-200. * std::log10(1. - amount), slot.notePan));
    if (fluid_synth_get_gen(synth_, int(index), GEN_PAN) != pan)
        fluid_synth_set_gen(synth_, int(index), GEN_PAN, pan);
    if (fluid_synth_get_gen(synth_, int(index), GEN_CUSTOM_BALANCE) != balance)
        fluid_synth_set_gen(synth_, int(index), GEN_CUSTOM_BALANCE, balance);
}
void Sf2Instrument::setNotePan(std::uint64_t id, double value) {
    for (std::size_t i = 0; i < slots_.size(); ++i)
        if (slots_[i].id == id) {
            slots_[i].notePan = value;
            applyNotePan(i);
        }
}
void Sf2Instrument::releaseAllNotes(std::uint64_t throughId) {
    for (const auto &slot : slots_) if (slot.id && slot.id<=throughId && !slot.releasing) noteOff(slot.id);
}
void Sf2Instrument::beginRecordingLoopIteration() noexcept {
    cw_fluid_reset_idle_voice_gains(synth_);
}
void Sf2Instrument::silence() {
    restoreFadeOffset_=64;
    // Only the first 128 channels produce voices. The rest are silent
    // controller shadows. One global all-sounds-off visits the same
    // sounding voices once, instead of scanning all 512 slots 128 times.
    fluid_synth_all_sounds_off(synth_,-1);
    cw_fluid_reset_transport_audio(synth_);
    slots_ = {};
}
void Sf2Instrument::render(float *output, int frames) {
    consumeTone();
    if (frames > 0){
        fluid_synth_write_float(synth_, frames, output, 0, 2, output, 1, 2);
        const auto fade=std::min<unsigned>(unsigned(frames),64-restoreFadeOffset_);
        for(unsigned i=0;i<2*fade;++i)output[i]+=restoreFade_[2*restoreFadeOffset_+i];
        restoreFadeOffset_+=fade;
    }
}
std::size_t Sf2Instrument::logicalVoices() const {
    size_t n = 0;
    for (auto &s : slots_)
        if (s.id && !s.releasing)
            ++n;
    return n;
}
} // namespace cw

namespace cw {bool Sf2Instrument::isNoteHeld(std::uint64_t id) const {return id && std::any_of(slots_.begin(),slots_.end(),[&](const auto &v){return v.id==id && !v.releasing;});}}
