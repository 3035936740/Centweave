// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PreparedProgramInstrument.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/LivePluginProgramInput.h"
#include "plugins/OutputRouting.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
namespace cw {
PreparedProgramInstrument::PreparedProgramInstrument(std::vector<Receiver> receivers,double rate,bool followTailChanges,
        std::optional<std::uint32_t> fixedLatency):rate_(rate){
    if(!std::isfinite(rate) || rate<=0 || rate>768000 || receivers.empty() || receivers.size()>PluginProgramVoices::maxReceivers)throw std::runtime_error("Invalid prepared program instrument capacity");
    std::vector<PluginProgramVoices::Receiver> sources;sources.reserve(receivers.size());slots_.reserve(receivers.size());
    for(auto &r:receivers){
        if(!r.key || !r.instrument || r.address.channel>15 || (r.program && *r.program>127))throw std::runtime_error("Invalid prepared program instrument binding");
        const auto inputs=r.instrument->inputBusInfo();
        if(inputs.size()!=r.instrument->inputBusCount() || inputs.size()>32)throw std::runtime_error("Invalid program receiver input layout");
        for(std::size_t b=0;b<inputs.size();++b){
            if(!inputs[b].channels || inputs[b].channels>8 || (inputs[b].stableId && inputs[b].id==UINT32_MAX))throw std::runtime_error("Invalid program receiver input identity");
            for(std::size_t a=0;a<b;++a)if(inputs[b].stableId && inputs[a].stableId && inputs[b].id==inputs[a].id)throw std::runtime_error("Duplicate program receiver input identity");
        }
        if(slots_.empty())inputs_=inputs;
        const auto tail=r.instrument->tailFrames();
        if(!tail)tail_.reset();else if(tail_)tail_=std::max(*tail_,*tail);
        if(!tail || r.opaqueSysEx)releaseTail_.reset();else if(releaseTail_)releaseTail_=std::max(*releaseTail_,*tail);
        pitch_&=r.instrument->supportsLivePitch();pressure_&=r.instrument->supportsPressure();brightness_&=r.instrument->supportsBrightness();
        notePan_ |= r.instrument->supportsNotePan();
        const auto cc=r.instrument->midiCCCapabilities();
        Slot slot{r.key,r.address,r.program,r.retireAt,r.instrument.get(),cc};
        slot.releaseFrames=tail.value_or(0);
        if(!mapPluginPortOrder(inputs_,inputs,slot.inputOrder))
            throw std::runtime_error("Program receiver input identities differ");
        slot.sysEx=r.instrument->midiSysExTransportSupported();
        slot.opaqueHistory=r.opaqueSysEx;slot.sharedControls=r.sharedControls;slot.globalNotes=r.globalNotes;
        slot.modeChannels=r.modeChannels;
        const auto programs=r.instrument->midiProgramCapabilities();
        slot.stopTransportOnRetirement=programs.stopTransportOnRetirement!=0;
        if(r.opaqueSysEx || r.modeChannels)slot.programs=programs;
        if(r.opaqueSysEx){if(!slot.sysEx)throw std::runtime_error("Plugin SysEx unavailable on prepared event port");tail_.reset();}
        const auto parameters=r.instrument->parameters();
        if(slots_.empty()){
            for(const auto &p:parameters)if(p.id!=UINT32_MAX && !p.programSelector && r.instrument->supportsParameterAutomation(p.id))automation_.push_back({p.id});
        }else std::erase_if(automation_,[&](const auto &a){const auto p=std::find_if(parameters.begin(),parameters.end(),[&](const auto &p){return p.id==a.id;});return p==parameters.end() || p->programSelector || !r.instrument->supportsParameterAutomation(a.id);});
        if(cc.supports(r.address.channel,64))slot.pedalAliases[64]|=1;
        if(cc.supports(r.address.channel,66))slot.pedalAliases[66]|=2;
        if(const auto mapping=r.instrument->midiParameterMap()){
            slot.rawMidiControllers=false;
            const auto &m=(*mapping)[r.address.channel];
            if(cc.supports(r.address.channel,64))slot.pedalParameters[0]=m[64].id;
            if(cc.supports(r.address.channel,66))slot.pedalParameters[1]=m[66].id;
            for(unsigned c=0;c<128;++c)if(m[c].id!=UINT32_MAX){
                if(cc.supports(r.address.channel,64) && m[c].id==m[64].id)slot.pedalAliases[c]|=1;
                if(cc.supports(r.address.channel,66) && m[c].id==m[66].id)slot.pedalAliases[c]|=2;
            }
        }
        // A private VST3 can expose note IDs and expression without a MIDI
        // pedal assignment. Take ownership from the onset if its lane uses
        // such a pedal, so the SDK never sees an early physical key release.
        if(!slot.opaqueHistory && !slot.sharedControls && !slot.globalNotes && !slot.modeChannels &&
           r.instrument->supportsLivePitch()){
            for(const unsigned pedal:{64u,66u})if(!cc.supports(r.address.channel,pedal)){
                const auto bit=r.requestedHostPedals&Slot::pedalBit(pedal);
                slot.hostPedals|=bit;
                slot.pedalAliases[pedal]|=static_cast<unsigned char>(bit);
            }
        }
        slot.damperKnown=!cc.supports(r.address.channel,64);slot.sostenutoKnown=!cc.supports(r.address.channel,66);
        // Native preset state cannot generally reveal pedal/gate state. Keep
        // potentially sustained receivers until explicit pedal releases or Stop.
        if(!slot.damperKnown || !slot.sostenutoKnown)tail_.reset();
        slot.followTailChanges=followTailChanges && !r.opaqueSysEx;
        slots_.push_back(slot);
        sources.push_back({r.key,std::move(r.instrument),r.audibleAt,r.opaqueSysEx,r.discardPreparationAudio,slot.followTailChanges});
    }
    voices_=std::make_unique<PluginProgramVoices>(std::move(sources),fixedLatency);outputs_.resize(voices_->outputBusInfo().size());
}
bool PreparedProgramInstrument::retainPedals(Slot &s){
    return voices_->retain(s.key,(s.modeChannels && !s.closed) ||
        !s.damperKnown || !s.sostenutoKnown || s.damper || s.sostenuto);
}
std::optional<std::uint32_t> PreparedProgramInstrument::releaseTailFrames(std::uint64_t boundary)const noexcept {
    const bool releasing=voices_->heldVoices() || std::any_of(slots_.begin(),slots_.end(),[](const auto &receiver){
        return receiver.active && !receiver.closed && receiver.playedNote &&
            ((receiver.damperKnown && receiver.damper) || (receiver.sostenutoKnown && receiver.sostenuto));
    });
    const bool changedTail=tailUnknown_.load();
    if(changedTail || !releaseTail_ || *releaseTail_==UINT32_MAX){
        const bool mayHaveTail=releasing || std::any_of(slots_.begin(),slots_.end(),[](const auto &receiver){
            return receiver.lastReleaseFrame>=0;
        });
        if(!mayHaveTail)return 0;
        return changedTail?std::nullopt:releaseTail_;
    }
    if(releasing){
        // A zero-length tail can change on the first release block. Keep a
        // dynamic receiver eligible for handoff until it processes the release.
        if(!*releaseTail_ && std::any_of(slots_.begin(),slots_.end(),[](const auto &s){
            return s.active && s.followTailChanges && s.playedNote && !s.closed;
        }))return std::nullopt;
        return releaseTail_;
    }
    std::uint32_t remaining=0;
    for(const auto &receiver:slots_){
        if(receiver.lastReleaseFrame<0)continue;
        const auto release=std::uint64_t(receiver.lastReleaseFrame);
        if(release>boundary)continue;
        const auto elapsed=boundary-release;
        if(elapsed<receiver.releaseFrames)
            remaining=std::max(remaining,receiver.releaseFrames-std::uint32_t(elapsed));
    }
    return remaining;
}
bool PreparedProgramInstrument::activate(Slot &s){
    if(s.closed || !voices_->activate(s.key))return false;
    if(!s.active){
        const bool native=s.hostPedals || (s.mpeMasterPressure && !s.source->supportsMpeMasterExpression(false)) || (s.mpeMasterBrightness && !s.source->supportsMpeMasterExpression(true)) ||
            (s.inputMasterPitch && !s.source->supportsMpeMasterPitch() && !s.opaqueHistory);
        if(native)for(const auto &previous:slots_)if(previous.current && previous.active && !previous.closed && previous.address==s.address){
            if(previous.damperKnown){s.damperKnown=true;s.damper=previous.damper;}
            if(previous.sostenutoKnown){s.sostenutoKnown=true;s.sostenuto=previous.sostenuto;}
            break;
        }
        s.active=true;
        if(native && !normalizeNativePedals(s)){fail();return false;}
        if(s.mpeMasterPitch && !s.source->setMpeMasterPitch(*s.mpeMasterPitch)){fail();return false;}
        for(bool brightness:{false,true})if(const auto &value=brightness?s.mpeMasterBrightness:s.mpeMasterPressure;value)
            if(s.source->supportsMpeMasterExpression(brightness) && !s.source->setMpeMasterExpression(*value,brightness)){fail();return false;}
        for(const auto &a:automation_)if(a.present && !automate(s,a.id,a.value)){fail();return false;}}
    return retainPedals(s);
}
bool PreparedProgramInstrument::automate(Slot &s,std::uint32_t id,double value){
    const bool pedal=id==s.pedalParameters[0] || id==s.pedalParameters[1];
    const bool retained=(s.damperKnown && s.damper) || (s.sostenutoKnown && s.sostenuto);
    if(!s.source->setAutomationParameter(id,s.ownsExpressionPedals && pedal?0:value))return false;
    if(id==s.pedalParameters[0]){s.damperKnown=value==0 || value==1;s.damper=value==1;}
    if(id==s.pedalParameters[1]){
        if(value==1 && !s.sostenuto)for(auto &v:expressions_)if(v.id && v.receiver==s.key && !v.released)v.sostenuto=true;
        if(value==0)for(auto &v:expressions_)if(v.receiver==s.key)v.sostenuto=false;
        s.sostenutoKnown=value==0 || value==1;s.sostenuto=value==1;
    }
    if(pedal && !s.ownsExpressionPedals && s.playedNote && retained && value==0 && !s.damper && !s.sostenuto)
        s.lastReleaseFrame=frame_;
    if(pedal && !flushPedalVoices(s))return false;
    return retainPedals(s);
}
bool PreparedProgramInstrument::supportsParameterAutomation(std::uint32_t id)const{
    return std::any_of(automation_.begin(),automation_.end(),[&](const auto &a){return a.id==id;});
}
std::vector<std::uint32_t> PreparedProgramInstrument::automationParameterIds()const{
    std::vector<std::uint32_t> ids;ids.reserve(automation_.size());for(const auto &a:automation_)ids.push_back(a.id);return ids;
}
bool PreparedProgramInstrument::lastAutomationValue(std::uint32_t id,double &value)const noexcept{
    const auto a=std::find_if(automation_.begin(),automation_.end(),[&](const auto &a){return a.id==id;});if(a==automation_.end() || !a->present)return false;value=a->value;return true;
}
bool PreparedProgramInstrument::setAutomationParameter(std::uint32_t id,double value){
    return applyAutomationParameter(id,value,false);
}
bool PreparedProgramInstrument::applyAutomationParameter(std::uint32_t id,double value,bool healthyOnly){
    if((!healthyOnly && invalid_.load()) || exhausted_ || id==UINT32_MAX || !std::isfinite(value) || value<0 || value>1)return false;
    const auto a=std::find_if(automation_.begin(),automation_.end(),[&](const auto &a){return a.id==id;});if(a==automation_.end())return false;
    for(auto &s:slots_)if(s.active && !voices_->finished(s.key)){
        if(healthyOnly && s.source->processingSuspendedForRestart())continue;
        if(!automate(s,id,value)){fail();return false;}
    }
    a->value=value;a->present=true;return true;
}
bool PreparedProgramInstrument::supportsMidiController(unsigned cc)const{
    if(cc==123)return true; // Explicit Note Off routing; native CC123 is unnecessary.
    if(cc>127)return false;
    return std::any_of(slots_.begin(),slots_.end(),[&](const auto &s){return s.handlesUnmappedPedal(s.address,cc) || s.cc.supports(s.address.channel,cc);});
}
bool PreparedProgramInstrument::supportsContextMpeMasterExpression(MidiControlAddress address,bool brightness)const noexcept{
    if(!address.context || address.context==UINT64_MAX || address.channel>15)return false;
    bool any=false;
    for(const auto &s:slots_)if(s.address==address){any=true;if(s.sharedControls || s.opaqueHistory || !s.source->supportsMpeMasterExpression(brightness))return false;}
    return any;
}
bool PreparedProgramInstrument::supportsPlaybackMasterExpression(MidiControlAddress address,bool brightness)const{
    if(!address.context || address.context==UINT64_MAX || address.channel>15)return false;
    bool any=false;
    for(const auto &s:slots_)if(s.address==address){any=true;if(s.opaqueHistory || !(s.source->supportsMpeMasterExpression(brightness) || (brightness?s.source->supportsBrightness():s.source->supportsPressure())))return false;}
    return any;
}
bool PreparedProgramInstrument::setContextMpeMasterExpression(MidiControlAddress address,double value,bool brightness){return setMasterExpression(address,value,brightness,false);}
bool PreparedProgramInstrument::setMasterExpression(MidiControlAddress address,double value,bool brightness,
                                                    bool scheduled,bool healthyOnly){
    if((!healthyOnly && invalid_.load()) || exhausted_ || !std::isfinite(value) || value<0 || value>1 || !(scheduled?supportsPlaybackMasterExpression(address,brightness):supportsContextMpeMasterExpression(address,brightness)))return false;
    const auto inScope=[&](const Slot &s){
        return s.address==address && (!healthyOnly || !s.source->processingSuspendedForRestart());
    };
    if(std::any_of(slots_.begin(),slots_.end(),[&](const auto &s){return inScope(s) && (s.mpeMasterPressure || s.mpeMasterBrightness) && s.scheduledExpressions!=scheduled;}))return false;
    if(std::none_of(slots_.begin(),slots_.end(),[&](const auto &s){return inScope(s) && !s.closed && (!s.active || !voices_->finished(s.key));}))return healthyOnly;
    for(auto &s:slots_)if(inScope(s) && s.active && !s.closed && !voices_->finished(s.key)){
        if(s.source->supportsMpeMasterExpression(brightness)){
            if(!s.source->setMpeMasterExpression(value,brightness)){fail();return false;}
        }else {if(!normalizeNativePedals(s)){fail();return false;}for(const auto &voice:expressions_)if(voice.id && voice.receiver==s.key && voices_->isNoteHeld(voice.id)){
            const auto combined=brightness?std::clamp(voice.brightness+value-64./127,0.,1.):std::max(voice.pressure,value);
            if(!voices_->setExpression(voice.id,brightness?2u:1u,combined)){fail();return false;}
        }}
    }
    for(auto &s:slots_)if(inScope(s)){(brightness?s.mpeMasterBrightness:s.mpeMasterPressure)=value;s.scheduledExpressions=scheduled;}
    return true;
}
void PreparedProgramInstrument::setNotePan(std::uint64_t id, double pan) {
    const auto receiver = voices_->noteReceiver(id);
    if (!receiver) return;
    auto *target = slot(*receiver);
    if (target && target->source && target->source->supportsNotePan())
        target->source->setNotePan(id, pan);
}
bool PreparedProgramInstrument::setExpression(std::uint64_t id,double value,bool brightness,bool healthyOnly){
    if((!healthyOnly && invalid_.load()) || exhausted_ || !id || !std::isfinite(value) || value<0 || value>1)return false;
    auto found=std::find_if(expressions_.begin(),expressions_.end(),[&](const auto &v){return v.id==id;});
    if(found==expressions_.end())return false;auto *s=slot(found->receiver);if(!s)return false;
    if(healthyOnly && s->source->processingSuspendedForRestart())return true;
    auto combined=value;const auto &master=brightness?s->mpeMasterBrightness:s->mpeMasterPressure;
    if(master && !s->source->supportsMpeMasterExpression(brightness))combined=brightness?std::clamp(value+*master-64./127,0.,1.):std::max(value,*master);
    if(!voices_->setExpression(id,brightness?2u:1u,combined))return false;
    (brightness?found->brightness:found->pressure)=value;return true;
}
void PreparedProgramInstrument::noteOff(std::uint64_t id){
    if(!id)return;auto found=std::find_if(expressions_.begin(),expressions_.end(),[&](const auto &v){return v.id==id;});
    if(found==expressions_.end()){voices_->noteOff(id);return;}auto *s=slot(found->receiver);
    const bool native=s && s->ownsExpressionPedals;
    if(native && (s->damper || (s->sostenuto && found->sostenuto))){found->released=true;return;}
    if(voices_->noteOff(id)){
        if(s && s->source->isMpeNoteOffDeferred(id)){found->released=true;return;}
        if(s && !(s->damper || (s->sostenuto && found->sostenuto)))s->lastReleaseFrame=frame_;
        *found={};
    }
}
void PreparedProgramInstrument::releaseAllNotes(std::uint64_t through){for(auto &voice:expressions_)if(voice.id && voice.id<=through)noteOff(voice.id);}
bool PreparedProgramInstrument::hasRunningNote(std::uint64_t id){
    const auto key=voices_->noteReceiver(id);
    const auto *receiver=key?slot(*key):nullptr;
    return receiver && !receiver->source->processingSuspendedForRestart();
}
void PreparedProgramInstrument::releaseReceiverNotes(std::uint64_t receiver){for(auto &voice:expressions_)if(voice.id && voice.receiver==receiver)noteOff(voice.id);}
bool PreparedProgramInstrument::normalizeNativePedals(Slot &s,bool force){
    if(s.ownsExpressionPedals && !force)return true;
    std::array<MidiCCMessage,2> messages{};unsigned count=0;
    if(s.damperKnown && s.cc.supports(s.address.channel,64))messages[count++]={s.address.channel,64,0};
    if(s.sostenutoKnown && s.cc.supports(s.address.channel,66))messages[count++]={s.address.channel,66,0};
    if(!s.source->sendMidiCCBatch({messages.data(),count}))return false;
    s.ownsExpressionPedals=true;return true;
}
bool PreparedProgramInstrument::flushPedalVoices(Slot &s){
    for(auto &voice:expressions_)if(voice.id && voice.receiver==s.key && voice.released && !s.damper && !(s.sostenuto && voice.sostenuto)){
        if(!voices_->noteOff(voice.id))return false;
        s.lastReleaseFrame=frame_;
        voice={};
    }return true;
}
bool PreparedProgramInstrument::supportsContextMpeMasterPitch(MidiControlAddress address)const noexcept{
    if(!address.context || address.context==UINT64_MAX || address.channel>15)return false;
    bool any=false;
    for(const auto &s:slots_)if(s.address==address){any=true;if(s.sharedControls || s.opaqueHistory || !s.source->supportsMpeMasterPitch())return false;}
    return any;
}
bool PreparedProgramInstrument::setContextMpeMasterPitch(MidiControlAddress address,double cents){
    return applyContextMpeMasterPitch(address,cents,false);
}
bool PreparedProgramInstrument::applyContextMpeMasterPitch(MidiControlAddress address,double cents,bool healthyOnly){
    if((!healthyOnly && invalid_.load()) || exhausted_ || !address.context || address.context==UINT64_MAX ||
       address.channel>15 || !validMpeMasterPitch(cents,true))return false;
    const auto inScope=[&](const Slot &s){
        return s.address==address && (!healthyOnly || !s.source->processingSuspendedForRestart());
    };
    bool any=false;
    for(const auto &s:slots_)if(inScope(s)){
        if(s.sharedControls || s.opaqueHistory || !s.source->supportsMpeMasterPitch() || s.inputMasterPitch ||
           !validMpeMasterPitch(cents,s.source->defersMpeNoteOffForPedals()))return false;
        any|=!s.closed && (!s.active || !voices_->finished(s.key));
    }
    if(!any)return healthyOnly;
    for(auto &s:slots_)if(inScope(s) && s.active && !s.closed && !voices_->finished(s.key)){
        if(!s.source->setMpeMasterPitch(cents)){
            // SDK queues on multiple instances cannot be rolled back. Stop the
            // whole group before rendering any partially updated source.
            fail();return false;
        }
    }
    for(auto &s:slots_)if(inScope(s))s.mpeMasterPitch=cents;
    return true;
}
bool PreparedProgramInstrument::setPlaybackMasterPitch(MidiControlAddress address,double cents){
    return applyPlaybackMasterPitch(address,cents,false);
}
bool PreparedProgramInstrument::applyPlaybackMasterPitch(MidiControlAddress address,double cents,bool healthyOnly){
    if((!healthyOnly && invalid_.load()) || exhausted_ || !address.context || address.context==UINT64_MAX ||
       address.channel>15 || !validMpeMasterPitch(cents,true))return false;
    const auto inScope=[&](const Slot &s){
        return s.address==address && (!healthyOnly || !s.source->processingSuspendedForRestart());
    };
    bool any=false;
    for(const auto &s:slots_)if(inScope(s)){
        if(s.mpeMasterPitch && !s.inputMasterPitch)return false; // Do not mix additive and full-Hz contracts.
        if(s.source->supportsMpeMasterPitch() &&
           (s.opaqueHistory || !validMpeMasterPitch(cents,s.source->defersMpeNoteOffForPedals())))return false;
        any|=!s.closed && (!s.active || !voices_->finished(s.key));
    }
    if(!any)return healthyOnly;
    for(auto &s:slots_)if(inScope(s) && s.active && !s.closed && !voices_->finished(s.key)){
        if(s.source->supportsMpeMasterPitch()){
            if(!s.source->setMpeMasterPitch(cents)){fail();return false;}
        }else if(!s.opaqueHistory){
            // A captured initial prefix shares control history, not note IDs.
            // As with scheduled native pressure/brightness, gate its known
            // pedals per receiver; opaque SysEx remains outside this contract.
            // Full-Hz curves stop at physical Note Off. Keep native SDK notes
            // alive under the host pedal gate, and apply only the manager to
            // their frozen member Hz. Held keys still use the compiled full-Hz
            // events, avoiding a second application of the same bend.
            if(!normalizeNativePedals(s)){fail();return false;}
            const auto factor=std::exp2(cents/1200);
            for(const auto &voice:expressions_)if(voice.id && voice.receiver==s.key && voice.released && voices_->isNoteHeld(voice.id)){
                const auto hz=voice.memberHz*factor;
                if(!std::isfinite(hz) || hz<=0 || hz>=rate_/2 || !voices_->setPitch(voice.id,hz)){fail();return false;}
            }
        }
    }
    for(auto &s:slots_)if(inScope(s)){s.inputMasterPitch=cents;if(s.source->supportsMpeMasterPitch())s.mpeMasterPitch=cents;}
    return true;
}
void PreparedProgramInstrument::setPitch(std::uint64_t id,double hz){
    const auto key=voices_->noteReceiver(id);const auto *s=key?slot(*key):nullptr;
    const auto memberHz=s && s->inputMasterPitch?hz*std::exp2(-*s->inputMasterPitch/1200):hz;
    if(s && s->source->supportsMpeMasterPitch())hz=memberHz;
    if(!voices_->setPitch(id,hz)){if(voices_->isNoteHeld(id))fail();return;}
    if(auto voice=std::find_if(expressions_.begin(),expressions_.end(),[&](const auto &v){return v.id==id;});voice!=expressions_.end())voice->memberHz=memberHz;
}
bool PreparedProgramInstrument::supportsPlannedController(std::uint64_t key,MidiControlAddress address,unsigned cc,unsigned value)const noexcept{
    if(address.channel>15 || cc>127 || value>127 ||
       ((cc==120 || cc==121 || cc==123 || cc==124 || cc==125 || cc==127) && value!=0) ||
       (cc==122 && value!=0 && value!=127))return false;
    const auto s=std::find_if(slots_.begin(),slots_.end(),[&](const auto &slot){return slot.key==key;});
    if(s==slots_.end())return false;
    if(s->modeChannels)return !s->handlesModeAddress(address) || s->cc.supports(address.channel,cc);
    if(s->address.context!=address.context || (s->address!=address && !s->opaqueHistory && !s->sharedControls))return true;
    return cc==123 || s->handlesUnmappedPedal(address,cc) || s->cc.supports(address.channel,cc);
}
bool PreparedProgramInstrument::sendContextSysExBatch(std::uint64_t context,std::span<const MidiSysExView> batch){
    return applyContextSysEx(context,batch,false);
}
bool PreparedProgramInstrument::applyContextSysEx(std::uint64_t context,std::span<const MidiSysExView> batch,bool healthyOnly){
    if(batch.empty())return true;
    if(!context || context==UINT64_MAX || (!healthyOnly && invalid_.load()) || exhausted_ || batch.size()>maxMidiSysExBatchMessages)return false;
    std::size_t remaining=maxMidiSysExBatchBytes;
    for(const auto &m:batch){if(!m.valid() || m.bytes.size()>remaining)return false;remaining-=m.bytes.size();}
    const auto live=[&](const Slot &s){return s.active && !s.closed && s.address.context==context &&
        !voices_->finished(s.key) && (!healthyOnly || !s.source->processingSuspendedForRestart());};
    bool any=false;
    for(const auto &s:slots_)if(live(s)){if(!s.sysEx)return false;any=true;}
    if(!any)return healthyOnly;
    for(auto &s:slots_)if(live(s))if(!s.source->sendMidiSysExBatch(batch)){
        // No cross-instance SDK rollback. Never render a partly delivered group.
        fail();return false;
    }
    for(auto &s:slots_)if(live(s)){
        // Arbitrary device commands may change gate/pedal state. Keep old epochs
        // until an explicit reset/release establishes known state or Clip end.
        s.damperKnown=s.sostenutoKnown=false;
        s.orderedSysExQueued=true;
        if(!voices_->markTailUnknown(s.key)){fail();return false;}
        if(!retainPedals(s)){fail();return false;}
    }
    if(!tailUnknown_.exchange(true) && tail_)tailChanged_.store(true);
    return true;
}
bool PreparedProgramInstrument::controlChange(MidiControlAddress address,unsigned cc,unsigned value){
    return applyControlChange(address,cc,value,false);
}
bool PreparedProgramInstrument::applyControlChange(MidiControlAddress address,unsigned cc,unsigned value,bool healthyOnly){
    if((!healthyOnly && invalid_.load()) || exhausted_ || address.channel>15 || value>127 ||
       cc>127 || ((cc==120 || cc==121 || cc==123 || cc==124 || cc==125 || cc==127) && value!=0) ||
       (cc==122 && value!=0 && value!=127))return false;
    const auto active=[&](const Slot &s){return s.active && !s.closed && !voices_->finished(s.key);};
    const auto running=[&](const Slot &s){return !healthyOnly || !s.source->processingSuspendedForRestart();};
    const auto live=[&](const Slot &s){return active(s) && running(s);};
    // This Clip owns one SDK instance across source channels. Keep the
    // original channel on every control and let that instance apply its
    // mode and pedal rules before updating the host's held-note records.
    for(auto &s:slots_)if(s.handlesModeAddress(address) && active(s)){
        if(!live(s))return true; // The shared mode receiver owns this entire context.
        if(!s.cc.supports(address.channel,cc))return false;
        if(!s.source->sendMidiCC({address.channel,cc,value})){fail();return false;}
        if(cc==120 || cc>=123){
            voices_->forgetReleasedReceiverNotes(s.key);
            for(auto &voice:expressions_)if(voice.id && voice.receiver==s.key && !voices_->isNoteHeld(voice.id))voice={};
            if(s.playedNote)s.lastReleaseFrame=frame_;
        }
        return true;
    }
    auto eligible=[&](const Slot &s){return live(s) &&
        (s.address==address || ((s.opaqueHistory || s.sharedControls) && s.address.context==address.context));};
    bool any=false;
    // Validate every live receiver before changing any SDK queue.
    for(const auto &s:slots_)if(eligible(s)){
        const bool queued=s.orderedNoteQueued || s.orderedSysExQueued;
        // A hard stop can discard earlier queued notes on a receiver bound
        // to this source. Preserve ordering for SysEx and shared voice ports.
        const bool clearsQueuedNotes=cc==120 && s.address==address && !s.opaqueHistory &&
            !s.globalNotes && !s.orderedSysExQueued;
        if((s.opaqueHistory || s.sharedControls) && !s.rawMidiControllers && queued && !clearsQueuedNotes &&
           (cc!=123 || (s.address!=address && s.cc.supports(address.channel,cc)))){
            orderUnsupported_.store(true);fail();return false;
        }
        if(cc!=123 && !s.handlesUnmappedPedal(address,cc) && !s.cc.supports(address.channel,cc))return false;
        any=true;
    }
    if(!any)return healthyOnly; // The replacement replays CCs for the stopped receivers.
    if(cc==123){
        // Keep native sustain/sostenuto and release tails. Sending both native
        // CC123 and explicit Note Off would invalidate SDK note-ID bookkeeping.
        for(auto &s:slots_)if(s.address==address && live(s))releaseReceiverNotes(s.key);
        const MidiCCMessage release{address.channel,cc,value};
        for(auto &s:slots_)if(eligible(s) && s.address!=address && s.cc.supports(address.channel,cc))
            if(!s.source->sendMidiCCBatch({&release,1})){
                if(s.source->takeMidiControlOrderRejection())orderUnsupported_.store(true);
                fail();return false;
            }
        return true;
    }
    const MidiCCMessage message{address.channel,cc,value};
    for(auto &s:slots_)if(eligible(s) && !s.handlesUnmappedPedal(address,cc)){
        auto delivered=message;
        if(s.address==address && s.ownsExpressionPedals && s.pedalAliases[cc])delivered.value=0;
        if(!s.source->sendMidiCCBatch({&delivered,1})){
            if(s.source->takeMidiControlOrderRejection())orderUnsupported_.store(true);
            // SDK queues have no cross-instance rollback. Never render a partly
            // delivered transaction: invalidate and rebuild the private group.
            fail();return false;
        }
    }
    if(cc==120 || cc>=124)for(auto &s:slots_)if(s.address==address && live(s)){
        if(!s.source->defersMpeNoteOffForPedals()){
            voices_->forgetReceiverNotes(s.key);for(auto &voice:expressions_)if(voice.receiver==s.key)voice={};
        }
        if(cc==120){
            s.lastReleaseFrame=-1;
            if(!s.globalNotes)s.orderedNoteQueued=false;
        }
    }
    if(cc==64 || cc==66 || cc==120 || cc==121 || cc>=124)
        for(auto &s:slots_)if(eligible(s) && s.source->defersMpeNoteOffForPedals()){
            voices_->forgetReleasedReceiverNotes(s.key);
            for(auto &voice:expressions_)if(voice.id && voice.receiver==s.key){
                if(!voices_->isNoteHeld(voice.id))voice={};
                else if(s.source->isMpeNoteOffDeferred(voice.id))voice.released=true;
            }
        }
    for(auto &s:slots_)if(eligible(s) && s.address!=address && !s.rawMidiControllers){
        // A foreign MIDI lane can alias mapped global pedal parameters. Keep
        // gate knowledge conservative; do not infer resets from a mapped CC.
        s.damperKnown=s.sostenutoKnown=false;if(!retainPedals(s)){fail();return false;}
    }
    for(auto &s:slots_)if(s.address==address && live(s)){
        const bool retained=(s.damperKnown && s.damper) || (s.sostenutoKnown && s.sostenuto);
        if(s.pedalAliases[cc]&1){s.damperKnown=true;s.damper=value>=64;}
        if(s.pedalAliases[cc]&2){
            if(value>=64 && !s.sostenuto)for(auto &v:expressions_)if(v.id && v.receiver==s.key && !v.released)v.sostenuto=true;
            if(value<64)for(auto &v:expressions_)if(v.receiver==s.key)v.sostenuto=false;
            s.sostenutoKnown=true;s.sostenuto=value>=64;
        }
        if(cc==121){
            if(s.rawMidiControllers){s.damperKnown=s.sostenutoKnown=true;s.damper=s.sostenuto=false;}
            else{
                // A mapped parameter named CC121 is not evidence that the
                // processor reset all gate state. Retain until explicit release.
                if(s.cc.supports(address.channel,64))s.damperKnown=false;
                if(s.cc.supports(address.channel,66))s.sostenutoKnown=false;
            }
        }
        if(cc==121 && s.ownsExpressionPedals){
            if(!normalizeNativePedals(s,true)){fail();return false;}
            for(auto &voice:expressions_)if(voice.id && voice.receiver==s.key){
                voice.sostenuto=false;
                if((s.source->supportsPressure() && !setExpression(voice.id,0,false,healthyOnly)) ||
                   (s.source->supportsBrightness() && !setExpression(voice.id,64./127,true,healthyOnly))){fail();return false;}
            }
        }
        if(!s.ownsExpressionPedals && s.playedNote && retained && !s.damper && !s.sostenuto)
            s.lastReleaseFrame=frame_;
        if((s.pedalAliases[cc] || cc==121) && (!flushPedalVoices(s) || !retainPedals(s))){fail();return false;}
    }
    // The private raw-MPE manager reset also resets the host value inherited by
    // future preset epochs. Reassert centre even if the plugin ignores CC121.
    if(cc==121){
        const auto anyInScope=[&](auto predicate){
            return std::any_of(slots_.begin(),slots_.end(),[&](const Slot &s){return s.address==address && running(s) && predicate(s);});
        };
        if(anyInScope([](const Slot &s){return s.mpeMasterPitch.has_value();})){
            const bool scheduled=anyInScope([](const Slot &s){return s.inputMasterPitch.has_value();});
            if(!(scheduled?applyPlaybackMasterPitch(address,0,healthyOnly):applyContextMpeMasterPitch(address,0,healthyOnly))){
                fail();return false;
            }
        }
        for(bool brightness:{false,true}){
            if(!anyInScope([&](const Slot &s){return (brightness?s.mpeMasterBrightness:s.mpeMasterPressure).has_value();}))continue;
            const bool scheduled=anyInScope([](const Slot &s){return s.scheduledExpressions;});
            if(!setMasterExpression(address,brightness?64./127:0,brightness,scheduled,healthyOnly)){fail();return false;}
        }
    }
    return true;
}
void PreparedProgramInstrument::endMidiControls(MidiControlAddress address){
    endProgramScope(address,false);
}
bool PreparedProgramInstrument::endProgramScope(MidiControlAddress address,bool healthyOnly){
    if((!healthyOnly && invalid_.load()) || exhausted_ || address.channel>=16)return false;
    const auto inScope=[&](const Slot &s){
        return s.address==address && (!healthyOnly || !s.source->processingSuspendedForRestart());
    };
    const auto live=[&](const Slot &s){return inScope(s) && s.active && !s.closed && !voices_->finished(s.key);};
    for(auto &s:slots_)if(live(s)){
        std::array<MidiCCMessage,32> messages{};unsigned count=0;
        const auto channels=s.modeChannels?unsigned(s.modeChannels):1u<<address.channel;
        for(unsigned channel=0;channel<16;++channel)if(channels&(1u<<channel))
            for(unsigned cc:{64u,66u})if(s.cc.supports(channel,cc))messages[count++]={channel,cc,0};
        if(!s.source->sendMidiCCBatch({messages.data(),count})){fail();return false;}
    }
    for(auto &s:slots_)if(live(s)){
        if(!s.ownsExpressionPedals && s.playedNote &&
           ((s.damperKnown && s.damper) || (s.sostenutoKnown && s.sostenuto)))s.lastReleaseFrame=frame_;
        s.damperKnown=s.sostenutoKnown=true;s.damper=s.sostenuto=false;s.current=false;
        if(s.modeChannels && s.playedNote)s.lastReleaseFrame=frame_;
        releaseReceiverNotes(s.key);s.closed=true;
        if(!retainPedals(s)){fail();return false;}
        if(!s.retired){if(!voices_->retire(s.key)){fail();return false;}s.retired=true;}
    }
    for(auto &s:slots_)if(inScope(s)){s.closed=true;s.current=false;}
    return true;
}
PreparedProgramInstrument::Slot *PreparedProgramInstrument::slot(std::uint64_t key)noexcept{
    const auto it=std::find_if(slots_.begin(),slots_.end(),[&](const auto &s){return s.key==key;});return it==slots_.end()?nullptr:&*it;
}
bool PreparedProgramInstrument::selectMidiProgramReceiver(MidiControlAddress address,std::uint64_t key,unsigned program){
    return selectProgram(address,key,program,false);
}
bool PreparedProgramInstrument::canSelectProgramDuringRestart(MidiControlAddress address,std::uint64_t key) const noexcept {
    const auto target=std::find_if(slots_.begin(),slots_.end(),[&](const Slot &s){return s.key==key;});
    if(target==slots_.end() || (target->address!=address && !target->handlesModeAddress(address)))return false;
    if(target->source->processingSuspendedForRestart())return true;
    // The previous owner of a scope may have missed pedal/manager changes.
    // The incoming position must replay that scope before activating a new epoch.
    return std::none_of(slots_.begin(),slots_.end(),[&](const Slot &s){
        return (s.address==address || s.handlesModeAddress(address)) &&
               (s.restartDependencies || (s.active && !s.closed && s.source->processingSuspendedForRestart()));
    });
}
std::uint64_t PreparedProgramInstrument::restartProgramDependencies(MidiControlAddress address,std::uint64_t key,
                                                                   unsigned program) const noexcept {
    const auto target=std::find_if(slots_.begin(),slots_.end(),[&](const Slot &s){return s.key==key;});
    if(target==slots_.end() || target->address!=address || target->program!=program ||
       target->active || target->retired || target->closed)return 0;

    std::uint64_t dependencies=0;
    for(std::size_t i=0;i<slots_.size();++i){
        const auto &s=slots_[i];
        if(s.address.context!=address.context)continue;
        // A single processor that also owns notes or MIDI modes on other
        // channels still needs a common replay. Shared history on separate
        // processors can preserve its normal foreign Program deliveries.
        if(s.globalNotes || s.modeChannels)return 0;
        const bool live=s.active && !s.closed && !voices_->finished(s.key);
        const bool suspended=s.source->processingSuspendedForRestart();
        if(s.address!=address){
            if(live && !suspended && s.opaqueHistory && !s.sharedControls &&
               !s.programs.supports(address.channel,program))return 0;
            continue;
        }
        dependencies|=s.restartDependencies;
        if(!live)continue;
        if(!suspended)return 0;
        dependencies|=std::uint64_t(1)<<i;
    }
    return dependencies;
}
bool PreparedProgramInstrument::deferProgramForRestart(MidiControlAddress address,std::uint64_t key,
                                                        unsigned program) noexcept {
    const auto dependencies=restartProgramDependencies(address,key,program);
    if(!dependencies || frame_<0 || !voices_->markInactiveRestartReceiverMissing(key,std::uint64_t(frame_)))return false;
    slot(key)->restartDependencies=dependencies;
    deferredRestartSources_.fetch_or(dependencies,std::memory_order_release);
    return true;
}
bool PreparedProgramInstrument::selectProgram(MidiControlAddress address,std::uint64_t key,unsigned program,bool healthyOnly){
    auto *s=slot(key);
    if((!healthyOnly && invalid_.load()) || exhausted_ || !s)return false;
    const auto running=[&](const Slot &r){return !healthyOnly || !r.source->processingSuspendedForRestart();};
    const MidiProgramMessage message{address.channel,program};
    if(s->modeChannels){
        if(!s->handlesModeAddress(address) || !s->active || s->closed ||
           !s->programs.supports(address.channel,program) || voices_->finished(s->key))return false;
        if(!running(*s))return true;
        if(s->source->sendMidiProgramBatch({&message,1}))return true;
        fail();return false;
    }
    if(s->address!=address || s->program!=program)return false;
    auto mirror=[&](const Slot &r){return r.opaqueHistory && !r.sharedControls && r.active && !r.closed && r.address.context==address.context && r.address.channel!=address.channel && !voices_->finished(r.key) && running(r);};
    for(const auto &r:slots_)if(mirror(r)){
        if(!r.rawMidiControllers && (r.orderedNoteQueued || r.orderedSysExQueued)){orderUnsupported_.store(true);fail();return false;}
        if(!r.programs.supports(address.channel,program))return false;
    }
    const bool defer=healthyOnly && !canSelectProgramDuringRestart(address,key);
    if(defer){
        if(!deferProgramForRestart(address,key,program))return false;
    }else if(running(*s) && !activate(*s))return false;
    for(auto &r:slots_)if(mirror(r))if(!r.source->sendMidiProgramBatch({&message,1})){fail();return false;}
    for(auto &other:slots_)if(other.address==address && running(other))other.current=!defer && &other==s;
    return true;
}
bool PreparedProgramInstrument::restoreMidiProgramReceiverState(MidiControlAddress address,std::span<const std::uint8_t> state,std::uint64_t key){
    return openProgramScope(address,state,key,false);
}
bool PreparedProgramInstrument::openProgramScope(MidiControlAddress address,std::span<const std::uint8_t> state,
                                                  std::uint64_t key,bool healthyOnly){
    auto *s=slot(key);
    if(!state.empty() || (!healthyOnly && invalid_.load()) || exhausted_ || !s ||
       (s->address!=address && !s->handlesModeAddress(address)))return false;
    if(healthyOnly && s->source->processingSuspendedForRestart())return true;
    if(!activate(*s))return false;
    for(auto &other:slots_)if(other.address==s->address &&
        (!healthyOnly || !other.source->processingSuspendedForRestart()))other.current=&other==s;
    return true;
}
bool PreparedProgramInstrument::startMidiNoteInProgramReceiver(std::uint64_t key,std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &history,MidiControlAddress address,bool mpeMember){
    return startProgramNote(key,id,hz,velocity,history,address,mpeMember,false);
}
bool PreparedProgramInstrument::startProgramNote(std::uint64_t key,std::uint64_t id,double hz,double velocity,
                                                 const NotePlaybackHistory &history,MidiControlAddress address,
                                                 bool mpeMember,bool healthyOnly){
    auto *s=slot(key);
    if((!healthyOnly && invalid_.load()) || exhausted_ || !s || (s->address!=address && !s->handlesModeAddress(address) &&
        !(s->globalNotes && s->address.context==address.context && address.channel<16)) || history.seconds!=0 || history.frequencySeconds!=0 || history.sampleOffsetSeconds!=0)return false;
    if(healthyOnly && (s->restartDependencies || s->source->processingSuspendedForRestart()))return true;
    const auto memberHz=s->inputMasterPitch?hz*std::exp2(-*s->inputMasterPitch/1200):hz;
    if(s->source->supportsMpeMasterPitch())hz=memberHz;
    auto free=std::find_if(expressions_.begin(),expressions_.end(),[](const auto &v){return !v.id;});if(free==expressions_.end())return false;
    // Receiver ownership and controls stay on the captured member address.
    const MidiControlAddress output{address.context,mpeInputNoteChannel(*s->source,address.channel,mpeMember)};
    if(!activate(*s) || !voices_->noteOn(key,id,hz,velocity,output))return false;
    s->playedNote=true;
    *free={id,key};free->memberHz=memberHz;
    for(bool brightness:{false,true})if((brightness?s->mpeMasterBrightness:s->mpeMasterPressure) && !s->source->supportsMpeMasterExpression(brightness))
        if(!setExpression(id,brightness?64./127:0,brightness,healthyOnly)){fail();return false;}
    if(s->opaqueHistory || s->sharedControls)s->orderedNoteQueued=true;
    return true;
}
void PreparedProgramInstrument::setEventProjectFrame(std::int64_t frame){
    if(frame<0 || (end_>=0 && frame!=end_)){fail();return;}frame_=frame;
}
void PreparedProgramInstrument::setTransport(double bpm,double beat,int n,int d,bool playing,bool loop,double a,double b){
    transport_={bpm,beat,a,b,transport_.increment,n,d,playing,loop,true};
}
void PreparedProgramInstrument::setTempoIncrement(double increment){transport_.increment=increment;}
void PreparedProgramInstrument::setOfflineRender(bool offline){for(auto &s:slots_)s.source->setOfflineRender(offline);}
void PreparedProgramInstrument::setPlaybackPreparation(bool enabled,std::stop_token cancel,bool replayAhead){for(auto &s:slots_)s.source->setPlaybackPreparation(enabled,cancel,replayAhead);}
void PreparedProgramInstrument::mainThreadTick(){for(auto &s:slots_)s.source->mainThreadTick();}
bool PreparedProgramInstrument::confirmReplayControls(){
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(40);
    const auto completed=completedReceivers_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<slots_.size();++i)
        if(slots_[i].active && !(completed&(std::uint64_t(1)<<i)) &&
           !confirmRemoteReplayControls(*slots_[i].source,deadline))return false;
    return !takeRestartRequest() && !processingSuspendedForRestart();
}
void PreparedProgramInstrument::allowDeferredClapRestarts(){
    for(auto &slot:slots_){
        allowDeferredClapRestart(*slot.source);
        allowDeferredIsolatedClapRestart(*slot.source);
    }
}
static bool canContinuePendingClapRestart(const IInstrument &source) noexcept {
    return canRenderDeferredClapRestart(source) || canRenderDeferredIsolatedClapRestart(source);
}
bool PreparedProgramInstrument::canRenderDeferredClapRestart()const noexcept {
    if(invalid_.load(std::memory_order_acquire) || processingSuspendedForRestart())return false;
    const auto completed=completedReceivers_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<slots_.size();++i)
        if(!(completed&(std::uint64_t(1)<<i)) && canContinuePendingClapRestart(*slots_[i].source))return true;
    return false;
}
bool PreparedProgramInstrument::takeRestartRequest(){
    const auto ignorableCompleted=[&]{
        const auto completed=completedReceivers_.load(std::memory_order_acquire);
        return completed & ~deferredRestartSources_.load(std::memory_order_acquire);
    };
    const auto completed=ignorableCompleted();
    bool changed=false;
    for(std::size_t i=0;i<slots_.size();++i){
        const auto bit=std::uint64_t(1)<<i;
        auto &source=*slots_[i].source;
        if((completed&bit) || !source.takeRestartRequest())continue;
        // Rendering could complete this receiver while its notice is being read.
        if(ignorableCompleted()&bit)continue;
        changed=true;
        if(!canContinuePendingClapRestart(source))invalid_.store(true,std::memory_order_release);
    }
    return changed;
}
bool PreparedProgramInstrument::processingSuspendedForRestart() const noexcept {
    if(deferredRestartSources_.load(std::memory_order_acquire))return true;
    const auto completed=completedReceivers_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<slots_.size();++i)
        if(!(completed&(std::uint64_t(1)<<i)) && slots_[i].source->processingSuspendedForRestart())return true;
    return false;
}
bool PreparedProgramInstrument::takeTailChange(){
    std::uint64_t changed=0;
    for(std::size_t i=0;i<slots_.size();++i)
        if(!slots_[i].followTailChanges && slots_[i].source->takeTailChange())changed|=std::uint64_t(1)<<i;
    if(changed){
        pendingUnknownTails_.fetch_or(changed,std::memory_order_release);
        if(!tailUnknown_.exchange(true) && tail_)tailChanged_.store(true);
    }
    return tailChanged_.exchange(false);
}
bool PreparedProgramInstrument::copyOutputBus(std::size_t bus,float *out,int frames)const{
    if(!out || bus>=outputs_.size() || frames<1 || frames!=rendered_)return false;std::copy_n(outputs_[bus].data(),frames*2,out);return true;
}
unsigned PreparedProgramInstrument::drainRestartAudio(float *out,int frames,std::uint64_t projectFrame,bool keepOtherReceivers,
                                                       std::optional<std::uint64_t> suspendedReceiver) noexcept {
    const auto prefix=voices_->drainRestartAudio(out,frames,projectFrame,keepOtherReceivers,suspendedReceiver);
    for(std::size_t bus=0;bus<outputs_.size();++bus)voices_->copyOutputBus(bus,outputs_[bus].data(),frames);
    rendered_=frames;
    return prefix;
}
unsigned PreparedProgramInstrument::drainReplayRestartAudio(int frames,std::uint64_t projectFrame) noexcept {
    rendered_=0;
    return voices_->drainRestartAudio(scratch_.data(),frames,projectFrame);
}
std::uint64_t PreparedProgramInstrument::skipIdleReplayBlocks(std::uint64_t frame,std::uint64_t limit) noexcept {
    if(invalid_.load(std::memory_order_acquire) || exhausted_ ||
       (end_>=0 && frame!=std::uint64_t(end_)) ||
       voices_->hasActiveRenderers() || processingSuspendedForRestart())return 0;
    // Let the ordinary render path apply scheduled epoch retirements.
    for(const auto &slot:slots_)if(!slot.retired)limit=std::min(limit,slot.retireAt);
    if(limit<=frame)return 0;
    // Match the block split of an ordinary replay up to the next boundary.
    constexpr std::uint64_t replayBlock=256;
    const auto skipped=(limit-frame)/replayBlock*replayBlock;
    if(skipped){
        end_=std::int64_t(frame+skipped);
        rendered_=0;
    }
    return skipped;
}
void PreparedProgramInstrument::render(float *output,int frames){
    render(output,frames,false);
}
void PreparedProgramInstrument::render(float *output,int frames,bool keepOtherReceivers){
    if(!output){inputSources_.fill(nullptr);fail();return;}
    renderBlock(output,frames,keepOtherReceivers);
}
void PreparedProgramInstrument::renderBlock(float *output,int frames,bool keepOtherReceivers,bool continueHealthyDuringRestart,
                                                const PreparedProgramInstrument *recoverFrom){
    const auto inputs=inputSources_;inputSources_.fill(nullptr);
    rendered_=0;
    if(frames<1 || frames>256){fail();return;}
    if(output)std::fill_n(output,frames*2,0.f);
    const auto failBlock=[&]{
        fail();
        if(output)std::fill_n(output,frames*2,0.f);
    };
    restartRenderPrefix_=unsigned(frames);
    if((invalid_.load() && !continueHealthyDuringRestart) || exhausted_ || frame_<0 ||
       (end_>=0 && frame_!=end_) || frame_>INT64_MAX-frames){fail();return;}
    // Only the render owner changes tail retirement. A receiver that already
    // finished stays finished, while a pending epoch also loses its old cutoff.
    auto changedTails=pendingUnknownTails_.exchange(0,std::memory_order_acquire);
    while(changedTails){
        const auto index=std::countr_zero(changedTails);
        voices_->markTailUnknown(slots_[index].key);
        changedTails&=changedTails-1;
    }
    // A processed initial receiver may contain note-free preparation audio.
    // Suppress its startup latency even at frame zero. Later activations use
    // their per-receiver audibleAt; plain/live voice banks keep their contract.
    const auto warmStart=output && std::any_of(slots_.begin(),slots_.end(),[](const auto &s){return s.sharedControls;})?voices_->latencyFrames():0u;
    const auto samplePosition=std::exchange(transportSamplePosition_,std::nullopt);
    for(int offset=0;offset<frames;){
        const auto at=std::uint64_t(frame_)+offset;unsigned count=frames-offset;
        const auto completed=completedReceivers_.load(std::memory_order_relaxed);
        for(std::size_t i=0;i<slots_.size();++i){
            // Finished receivers no longer consume sidechain or transport data.
            // Their old bus mapping may already have been invalidated.
            if(completed&(std::uint64_t(1)<<i))continue;
            auto &s=slots_[i];
            if(!s.retired && s.retireAt<=at){
                // Retire only after every same-frame Note On has been dispatched.
                // Unused epochs are discarded without starting their DSP.
                if(!voices_->retire(s.key)){failBlock();return;}
                s.retired=true;
                if(voices_->finished(s.key))continue;
            }
            if(!s.retired && s.retireAt>at)count=unsigned(std::min<std::uint64_t>(count,s.retireAt-at));
            if(continueHealthyDuringRestart && s.source->processingSuspendedForRestart())continue;
            s.source->setEventProjectFrame(std::int64_t(at));
            s.source->setTransportSamplePosition(samplePosition?std::optional(*samplePosition+offset):std::nullopt);
            for(std::size_t b=0;b<inputs_.size();++b)if(!s.source->setAudioInputBus(s.inputOrder[b],inputs[b]?inputs[b]+offset*2:nullptr)){
                failBlock();return;
            }
            if(transport_.valid){
                const auto &t=transport_;const double bpm=t.bpm+t.increment*offset;
                const double beat=t.beat+(t.bpm*offset+.5*t.increment*offset*offset)/(60*rate_);
                // A retired sequencer can finish its DSP tail without following the running song.
                const bool playing=t.playing && !(s.retired && s.stopTransportOnRetirement);
                s.source->setTransport(bpm,beat,t.numerator,t.denominator,playing,t.loop,t.loopStart,t.loopEnd);
                s.source->setTempoIncrement(t.increment);
            }
        }
        if(!voices_->render(scratch_.data(),int(count),at,keepOtherReceivers,continueHealthyDuringRestart,
                            recoverFrom?recoverFrom->voices_.get():nullptr)){failBlock();return;}
        // Publish only fully rendered retirements. A late notification from
        // one of these instances cannot affect the rest of the program bank.
        completedReceivers_.store(voices_->completedReceiverMask(),std::memory_order_release);
        // A receiver's trim uses its current tail, while outer transport
        // bounds stay conservative after any dynamic notification.
        if(voices_->takeTailChange() && !tailUnknown_.exchange(true) && tail_)tailChanged_.store(true);
        for(auto &s:slots_)s.orderedNoteQueued=s.orderedSysExQueued=false;
        if(output){
            const auto silence=at<warmStart?unsigned(std::min<std::uint64_t>(count,warmStart-at)):0u;
            std::fill_n(scratch_.data(),silence*2,0.f);
            std::copy_n(scratch_.data(),count*2,output+offset*2);
            for(std::size_t b=0;b<outputs_.size();++b){
                if(!voices_->copyOutputBus(b,scratch_.data(),int(count))){failBlock();return;}
                std::fill_n(scratch_.data(),silence*2,0.f);
                std::copy_n(scratch_.data(),count*2,outputs_[b].data()+offset*2);
            }
        }
        const auto prefix=voices_->restartRenderPrefix();
        offset+=count;
        if(processingSuspendedForRestart()){
            restartRenderPrefix_=unsigned(offset)-count+prefix;
            if(continueHealthyDuringRestart && prefix==count)continue;
            if(offset<frames){
                auto *destination=output?output+2*offset:scratch_.data();
                const auto drained=voices_->drainRestartAudio(destination,frames-offset,std::uint64_t(frame_)+offset,keepOtherReceivers);
                if(output)for(std::size_t b=0;b<outputs_.size();++b)
                    voices_->copyOutputBus(b,outputs_[b].data()+2*offset,frames-offset);
                if(prefix==count)restartRenderPrefix_+=drained;
            }
            break;
        }
    }
    end_=frame_+frames;
    if(output)rendered_=frames;
}
void PreparedProgramInstrument::silence(){voices_->silence();exhausted_=true;rendered_=0;}
}
