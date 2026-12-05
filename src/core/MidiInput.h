// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <stdexcept>
#include <functional>
#include <optional>
namespace cw {
inline unsigned midiInputLeadFrames(unsigned nativeFrames,double nativeRate,double engineRate){
    if(!nativeFrames || !std::isfinite(nativeRate) || !std::isfinite(engineRate) || nativeRate<=0 || engineRate<=0)
        throw std::invalid_argument("Invalid MIDI input audio period");
    const double converted=std::ceil(double(nativeFrames)*engineRate/nativeRate);
    if(!std::isfinite(converted) || converted<1 || converted>65536)throw std::invalid_argument("Unsupported MIDI input audio period");
    return unsigned(converted);
}
struct MidiMessage {
    unsigned status = 0, key = 0, value = 0;
    bool isExpressionController() const noexcept {return (status&240)==176 && key==11;}
};
inline bool isMidiPitchSensitivityData(unsigned controller,unsigned msb,unsigned lsb) noexcept {
    return msb==0 && lsb==0 && (controller==6 || controller==38 || controller==96 || controller==97);
}
class MpeInputZones {
    unsigned mono_=0; // MIDI Mode 4, indexed by manager channel.
public:
    unsigned lower=0,upper=0;

    int manager(unsigned channel) const noexcept {
        if(lower && channel<=lower)return 0;
        if(upper && channel>=15-upper)return 15;
        return -1;
    }

    void configure(unsigned channel,unsigned members) noexcept {
        auto &zone=channel==0?lower:upper;
        auto &other=channel==0?upper:lower;
        zone=members;
        if(zone)other=std::min(other,zone>=14?0u:14-zone);
        mono_&=(lower?1u:0u)|(upper?1u<<15:0u);
    }

    bool ignores(MidiMessage message) const noexcept {
        const unsigned channel=message.status&15,type=message.status&240;
        const int owner=manager(channel);
        if(owner<0)return false;
        const bool member=channel!=unsigned(owner);
        if(type==192 || (type==176 && (message.key==0 || message.key==32)))
            return member && !(mono_&(1u<<owner));
        if(type!=176)return false;
        const auto controller=message.key;
        if(controller==126 || controller==127){
            const unsigned basic=owner==0?1u:15u-upper;
            return channel!=basic || (controller==127 && message.value!=0);
        }
        return controller==124 || controller==125 ||
               (member && (controller==120 || controller==121));
    }

    void updateMode(MidiMessage message) noexcept {
        if((message.status&240)!=176 || (message.key!=126 && message.key!=127) || ignores(message))return;
        const int owner=manager(message.status&15);
        if(owner<0)return;
        const auto bit=1u<<owner;
        if(message.key==126)mono_|=bit;
        else mono_&=~bit;
    }
};
inline std::optional<MidiMessage> decodeMidi(std::uint32_t packed) {
    unsigned status = packed & 255, key = (packed >> 8) & 255, value = (packed >> 16) & 255;
    auto type = status & 240;
    if ((type != 128 && type != 144 && type != 176 && type != 160 && type != 192 && type != 208 && type != 224) || key > 127 || ((type!=192 && type!=208) && value > 127))
        return {};
    return MidiMessage{status, key, (type==192 || type==208)?0:value};
}
struct MidiStampedMessage {
    std::uint32_t packed=0,driverMillis=0;
    std::uint64_t timestampNs=0;
    bool audioRouted=false;
    std::uint64_t routeGeneration=0,inputOrder=0;
    std::uint64_t receivedAtNs=0; // Host time observed in the WinMM callback.
};
class MidiMessageQueue {
public:
    static constexpr unsigned maxPending=255;
private:
    static constexpr unsigned storageSize=maxPending+1;
    std::array<MidiStampedMessage, storageSize> values_{};
    std::atomic<unsigned> write_{0}, read_{0};
    std::atomic_flag producer_ = ATOMIC_FLAG_INIT;
    std::atomic<bool> failed_{false};

  public:
    bool push(std::uint32_t value,std::uint32_t driverMillis=0) noexcept {
        return pushStamped({value,driverMillis,0});
    }
    bool pushStamped(MidiStampedMessage value) noexcept {
        if (producer_.test_and_set(std::memory_order_acquire)) {
            failed_ = true;
            return false;
        }
        auto write = write_.load(std::memory_order_relaxed), next = (write + 1) % storageSize;
        bool accepted = next != read_.load(std::memory_order_acquire);
        if (accepted) {
            values_[write] = value;
            write_.store(next, std::memory_order_release);
        } else
            failed_ = true;
        producer_.clear(std::memory_order_release);
        return accepted;
    }
    std::optional<MidiStampedMessage> popStamped() noexcept {
        auto read = read_.load(std::memory_order_relaxed);
        if (read == write_.load(std::memory_order_acquire))
            return {};
        auto value = values_[read];
        read_.store((read + 1) % storageSize, std::memory_order_release);
        return value;
    }
    void fail() noexcept {
        failed_.store(true, std::memory_order_release);
    }
    std::optional<std::uint32_t> pop() noexcept {auto value=popStamped();return value?std::optional<std::uint32_t>(value->packed):std::nullopt;}
    bool takeFailure() noexcept {
        return failed_.exchange(false, std::memory_order_acq_rel);
    }
};
struct MidiAction {
    std::uint64_t id;
    unsigned key;
    double velocity;
    bool on;
    unsigned sourceChannel=0;
    double pitchCents=0; // Complete target at Note On, before SDK base-key allocation.
};
struct MidiExpression {std::uint64_t id;unsigned key;double value;bool brightness;double pitchCents=0;bool pitch=false;double memberValue=-1;};
class MidiPerformance {
    struct Key {
        std::uint64_t id=0;
        unsigned channel=0,key=0;
        bool released=false,sostenuto=false;
        double frozenPitch=0,frozenPressure=0,frozenBrightness=64./127;
    };
    // Pedal-held notes still own logical IDs after their physical keys are
    // released. Keep their capacity independent of an MPE zone's member count.
    std::array<Key,128> keys_{};
    std::array<bool,16> sustain_{},sostenuto_{};
    std::array<bool,16> sustainReceived_{},sostenutoReceived_{};
    struct ChannelPitch {unsigned bend=8192,msb=127,lsb=127,semitones=2,cents=0;};
    std::array<ChannelPitch,16> pitch_{};
    struct ChannelExpression {double pressure=0,brightness=64./127;bool pressureReceived=false,brightnessReceived=false;};
    std::array<ChannelExpression,16> controls_{};
    MpeInputZones zones_;
    unsigned count_=0;
    std::uint64_t counter_=1;
    std::uint64_t rejectedNoteOns_=0;
    int manager(unsigned channel) const {return zones_.manager(channel);}
    bool affected(unsigned source,unsigned target) const {
        return source==target || (manager(source)==int(source) && manager(target)==int(source));
    }
    double bend(unsigned channel) const {
        const auto &p=pitch_[channel];return (double(p.bend)-8192)/8192*(p.semitones*100.+p.cents);
    }
    double pitchValue(const Key &key) const {
        const int owner=manager(key.channel);
        const double own=key.released && owner>=0 && unsigned(owner)!=key.channel?key.frozenPitch:bend(key.channel);
        return own+(owner>=0 && unsigned(owner)!=key.channel?bend(unsigned(owner)):0);
    }
    double memberControlValue(const Key &key,bool brightness) const {
        const int owner=manager(key.channel);const auto &own=controls_[key.channel];
        return key.released && owner>=0 && unsigned(owner)!=key.channel?(brightness?key.frozenBrightness:key.frozenPressure):(brightness?own.brightness:own.pressure);
    }
    double memberControl(const Key &key,bool brightness) const {
        const int owner=manager(key.channel);
        return owner>=0 && unsigned(owner)!=key.channel?memberControlValue(key,brightness):-1;
    }
    double controlValue(const Key &key,bool brightness) const {
        const int owner=manager(key.channel);
        const double value=memberControlValue(key,brightness);
        if(owner<0 || unsigned(owner)==key.channel)return value;
        const auto &master=controls_[unsigned(owner)];
        // Preserve independent note pressure; CC74 combines around its neutral midpoint.
        return brightness?std::clamp(value+master.brightness-64./127,0.,1.):std::max(value,master.pressure);
    }
    bool receives(const Key &key,unsigned source) const {
        return key.id && affected(source,key.channel) &&
            !(key.released && manager(key.channel)>=0 && manager(source)!=int(source));
    }
    bool heldByPedal(const Key &key) const {
        const int owner=manager(key.channel);const unsigned channel=owner<0?key.channel:unsigned(owner);
        return sustain_[channel] || (sostenuto_[channel] && key.sostenuto);
    }
    void releasePhysicalKey(Key &key) {
        if(key.released)return;
        key.frozenPitch=bend(key.channel);key.frozenPressure=controls_[key.channel].pressure;
        key.frozenBrightness=controls_[key.channel].brightness;key.released=true;
    }
  public:
    using Sink=std::function<void(MidiAction)>;
    using ExpressionSink=std::function<void(MidiExpression)>;
    using PhysicalReleaseSink=std::function<void(MidiAction)>;
    using MasterExpressionSink=std::function<void(unsigned,double,bool)>;
    using PedalSink=std::function<void(unsigned,unsigned,unsigned)>;
    std::optional<double> masterExpression(unsigned source,bool brightness)const noexcept {
        if(source>15)return {};const int owner=manager(source);if(owner<0)return {};
        const auto &control=controls_[unsigned(owner)];
        if(!(brightness?control.brightnessReceived:control.pressureReceived))return {};
        return brightness?control.brightness:control.pressure;
    }
    using MasterPitchSink=std::function<void(unsigned,double)>;
    bool isMpeMember(unsigned source)const noexcept {
        if(source>15)return false;
        const int owner=manager(source);
        return owner>=0 && unsigned(owner)!=source;
    }
    double masterPitchCents(unsigned source)const noexcept {if(source>15)return 0;const auto owner=manager(source);return owner<0?0:bend(unsigned(owner));}
    std::optional<bool> pedalState(unsigned source,bool sostenuto=false)const noexcept {
        if(source>15)return {};const auto owner=manager(source);const auto channel=owner<0?source:unsigned(owner);
        if(!(sostenuto?sostenutoReceived_[channel]:sustainReceived_[channel]))return {};
        return sostenuto?sostenuto_[channel]:sustain_[channel];
    }
    // Copy controller/expression state at a stopped-audio handoff; never reuse a live ID.
    void copyIdleState(const MidiPerformance &other){const auto floor=counter_;*this=other;releaseNotes([](MidiAction){});counter_=std::max(counter_,floor);}
    bool ignoresMessage(MidiMessage m) const noexcept {return zones_.ignores(m);}
    bool translatesController(MidiMessage m) const noexcept {
        if(ignoresMessage(m))return true;
        if((m.status&240)!=176)return false;
        const auto &p=pitch_[m.status&15];
        return m.key==64 || m.key==66 || m.key==74 || m.key==123 ||
            isMidiPitchSensitivityData(m.key,p.msb,p.lsb) ||
            ((m.key==6 || m.key==38) && p.msb==0 && p.lsb==6);
    }
    unsigned voices() const {return count_;}
    static constexpr unsigned voiceCapacity() noexcept {return 128;}
    std::uint64_t rejectedNoteOns() const noexcept {return rejectedNoteOns_;}
    double currentPitchBendCents(unsigned channel) const {
        return channel<16?pitchValue(Key{.channel=channel}):0.;
    }
    unsigned lowerZoneMembers() const {return zones_.lower;}
    unsigned upperZoneMembers() const {return zones_.upper;}
    unsigned controllerTargets(unsigned channel) const {unsigned mask=0;if(channel<16)for(unsigned c=0;c<16;++c)if(affected(channel,c))mask|=1u<<c;return mask;}
    void releaseKey(Key &key,const Sink &sink){
        if(!key.id)return;sink({key.id,key.key,0,false,key.channel});key={};--count_;
    }
    void release(unsigned channel,unsigned key,const Sink &sink){
        for(auto &voice:keys_)if(voice.id && voice.channel==channel && voice.key==key)releaseKey(voice,sink);
    }
    void releaseNotes(const Sink &sink){for(auto &voice:keys_)releaseKey(voice,sink);}
    void panic(const Sink &sink){
        releaseNotes(sink);
        sustain_.fill(false);sostenuto_.fill(false);controls_.fill(ChannelExpression{});
        sustainReceived_.fill(true);sostenutoReceived_.fill(true);
        for(auto &p:pitch_){p.bend=8192;p.msb=p.lsb=127;}
    }
    void resetInput(const Sink &sink){panic(sink);zones_={};pitch_.fill(ChannelPitch{});sustainReceived_.fill(false);sostenutoReceived_.fill(false);rejectedNoteOns_=0;}
    void dispatch(MidiMessage message,const Sink &sink,const ExpressionSink &expression={},const PhysicalReleaseSink &physicalRelease={},const MasterPitchSink &masterPitch={},const MasterExpressionSink &masterExpressionSink={},const PedalSink &pedal={}){
        if(message.status<128 || message.status>239 || message.key>127 || message.value>127)return;
        const unsigned channel=message.status&15,type=message.status&240;auto &pitch=pitch_[channel];
        if(ignoresMessage(message))return;
        std::array<double,16> oldMaster{};if(masterPitch)for(unsigned c=0;c<16;++c)oldMaster[c]=masterPitchCents(c);
        std::array<std::optional<double>,16> oldPressure{},oldBrightness{};
        if(masterExpressionSink)for(unsigned c=0;c<16;++c){oldPressure[c]=masterExpression(c,false);oldBrightness[c]=masterExpression(c,true);}
        auto sendMasterExpression=[&](bool brightness){if(masterExpressionSink)for(unsigned c=0;c<16;++c){
            auto &old=brightness?oldBrightness[c]:oldPressure[c];const auto value=masterExpression(c,brightness);
            if(old!=value){old=value;masterExpressionSink(c,value.value_or(brightness?64./127:0),brightness);}
        }};
        auto sendMaster=[&]{if(masterPitch)for(unsigned c=0;c<16;++c){const auto value=masterPitchCents(c);if(value!=oldMaster[c]){oldMaster[c]=value;masterPitch(c,value);}}};
        auto sendPitch=[&](unsigned source){sendMaster();if(expression)for(const auto &voice:keys_)if(receives(voice,source))expression({voice.id,voice.key,0,false,pitchValue(voice),true});};
        auto sendControl=[&](unsigned source,bool brightness){sendMasterExpression(brightness);if(expression)for(const auto &voice:keys_)if(receives(voice,source))expression({voice.id,voice.key,controlValue(voice,brightness),brightness,0,false,memberControl(voice,brightness)});};
        if(type==224){pitch.bend=message.key|(message.value<<7);sendPitch(channel);return;}
        if(type==176){
            if(message.key==101){pitch.msb=message.value;return;}
            if(message.key==100){pitch.lsb=message.value;return;}
            // Selecting an NRPN cancels RPN interpretation of subsequent Data Entry.
            if(message.key==99 || message.key==98){pitch.msb=pitch.lsb=127;return;}
            if(message.key==6 && pitch.msb==0 && pitch.lsb==6){
                if((channel!=0 && channel!=15) || message.value>15)return;
                constexpr std::array<unsigned,2> pedalControllers{64,66};
                std::array<int,16> old{};
                std::array<unsigned,2> oldPedalsDown{};
                for(unsigned c=0;c<16;++c){
                    old[c]=manager(c);
                    if(pedal)for(unsigned i=0;i<pedalControllers.size();++i)
                        if(pedalState(c,i==1).value_or(false))oldPedalsDown[i]|=1u<<c;
                }
                zones_.configure(channel,message.value);
                for(unsigned c=0;c<16;++c){
                    const int owner=manager(c);
                    if(old[c]==owner && owner!=int(channel))continue;
                    if(old[c]!=owner){
                        // Release already-keyed-off SDK tails and clear both old gates before Note Off.
                        if(pedal)for(unsigned i=0;i<pedalControllers.size();++i)
                            if(oldPedalsDown[i]&(1u<<c))pedal(c,pedalControllers[i],0);
                        for(auto &voice:keys_)if(voice.id && voice.channel==c)releaseKey(voice,sink);
                        pitch_[c]={};
                        controls_[c]={};
                        sustain_[c]=sostenuto_[c]=false;
                        sustainReceived_[c]=sostenutoReceived_[c]=false;
                    }
                    if(owner==int(channel)){
                        pitch_[c].semitones=c==channel?2:48;
                        pitch_[c].cents=0;
                    }
                }
                // Preserve the active RPN selector so repeated MCM Data Entry works.
                pitch_[channel].msb=0;pitch_[channel].lsb=6;
                // Removing the last zone still changes the projected master
                // values, even though there are no remaining members to update.
                sendMaster();sendMasterExpression(false);sendMasterExpression(true);
                if(manager(channel)==int(channel))sendPitch(channel);
                // With the old notes released, a rejoining channel can inherit its new manager's pedals.
                if(pedal)for(unsigned c=0;c<16;++c)if(old[c]!=manager(c))
                    for(unsigned i=0;i<pedalControllers.size();++i)
                        if(pedalState(c,i==1).value_or(false))pedal(c,pedalControllers[i],127);
                return;
            }
            if(isMidiPitchSensitivityData(message.key,pitch.msb,pitch.lsb)){
                const int owner=manager(channel);
                const int maxSemitones=owner<0?127:96;
                if(message.key==6 && message.value>unsigned(maxSemitones))return;
                if(message.key==38 && message.value>99)return;
                unsigned semitones=pitch.semitones,cents=pitch.cents;
                if(message.key==6)semitones=message.value;
                else if(message.key==38)cents=message.value;
                else {
                    // RP-018 changes bend sensitivity by one cent and ignores the value byte.
                    const int previous=int(semitones*100+cents);
                    const int next=std::clamp(previous+(message.key==96?1:-1),0,maxSemitones*100+99);
                    if(next==previous)return;
                    semitones=unsigned(next/100);
                    cents=unsigned(next%100);
                }
                if(owner<0 || unsigned(owner)==channel){
                    pitch.semitones=semitones;
                    pitch.cents=cents;
                    sendPitch(channel);
                    return;
                }
                // A member sensitivity applies to every member of the zone.
                // Commit the entire zone before notifying any receiver.
                unsigned members=0;
                for(unsigned c=0;c<16;++c){
                    if(manager(c)!=owner || c==unsigned(owner))continue;
                    members|=1u<<c;
                    pitch_[c].semitones=semitones;
                    pitch_[c].cents=cents;
                }
                if(expression)for(const auto &voice:keys_){
                    if(voice.id && !voice.released && (members&(1u<<voice.channel)))
                        expression({voice.id,voice.key,0,false,pitchValue(voice),true});
                }
                return;
            }
            if(message.key==121){
                // Zone-level controller reset; retain established bend sensitivities.
                for(unsigned c=0;c<16;++c)if(affected(channel,c)){
                    pitch_[c].bend=8192;pitch_[c].msb=pitch_[c].lsb=127;controls_[c]={};sustain_[c]=sostenuto_[c]=false;
                    sustainReceived_[c]=sostenutoReceived_[c]=true;
                    for(auto &voice:keys_)if(voice.id && voice.channel==c){voice.sostenuto=false;if(voice.released)releaseKey(voice,sink);}
                }
                sendPitch(channel);sendControl(channel,false);sendControl(channel,true);return;
            }
        }
        if(type==160 || type==208 || (type==176 && message.key==74)){
            if(type==160){
                // MPE Polyphonic Key Pressure is for notes on the manager
                // channel itself. Channel Pressure has the zone-wide scope.
                if(isMpeMember(channel))return;
                if(expression)for(const auto &voice:keys_)
                    if(voice.id && voice.channel==channel && voice.key==message.key)
                        expression({voice.id,voice.key,double(message.value)/127,false});
                return;
            }
            const bool brightness=type==176;const double value=double(type==208?message.key:message.value)/127;
            if(brightness){controls_[channel].brightness=value;controls_[channel].brightnessReceived=true;}
            else{controls_[channel].pressure=value;controls_[channel].pressureReceived=true;}
            sendControl(channel,brightness);return;
        }
        if(type==144 && message.value){
            // A pedal-held instance has already received its physical Note Off.
            // Reusing the key must not truncate its independent logical voice,
            // including ordinary MIDI outside an MPE zone.
            for(auto &voice:keys_)if(voice.id && voice.channel==channel && voice.key==message.key && !voice.released)releaseKey(voice,sink);
            auto found=std::find_if(keys_.begin(),keys_.end(),[](const auto &voice){return !voice.id;});
            if(found==keys_.end()){++rejectedNoteOns_;return;}
            *found={(std::uint64_t(1)<<62)|counter_++,channel,message.key};++count_;
            sink({found->id,message.key,double(message.value)/127,true,channel,pitchValue(*found)});
            if(expression && pitchValue(*found)!=0)expression({found->id,message.key,0,false,pitchValue(*found),true});
            if(expression){const int owner=manager(channel);const auto &control=controls_[channel];
                if(control.pressureReceived || (owner>=0 && controls_[unsigned(owner)].pressureReceived))expression({found->id,message.key,controlValue(*found,false),false,0,false,memberControl(*found,false)});
                if(control.brightnessReceived || (owner>=0 && controls_[unsigned(owner)].brightnessReceived))expression({found->id,message.key,controlValue(*found,true),true,0,false,memberControl(*found,true)});
            }
        }else if(type==128 || (type==144 && !message.value)){
            for(auto &voice:keys_)if(voice.id && voice.channel==channel && voice.key==message.key && !voice.released){
                if(physicalRelease)physicalRelease({voice.id,voice.key,double(message.value)/127,false,voice.channel});
                if(heldByPedal(voice))releasePhysicalKey(voice);
                else releaseKey(voice,sink);
            }
        }else if(type==176 && (message.key==64 || message.key==66 || message.key==120 || message.key==123 || message.key>=124)){
            // Accepted mode changes also release the logical keys. In MPE
            // the basic member is the command origin for the whole zone.
            if(message.key>=124 && message.key!=126 && message.value!=0)return;
            const auto owner=manager(channel);
            const auto scope=message.key>=126 && owner>=0?unsigned(owner):channel;
            if(owner>=0 && unsigned(owner)!=scope)return;
            zones_.updateMode(message);
            if(pedal && (message.key==64 || message.key==66)){
                // SDK receivers must see the gate before the logical releases it causes.
                const auto targets=controllerTargets(channel);
                for(unsigned c=0;c<16;++c)if(targets&(1u<<c))pedal(c,message.key,message.value);
            }
            if(message.key==64){sustain_[channel]=message.value>=64;sustainReceived_[channel]=true;}
            const bool capture=message.key==66 && message.value>=64 && !sostenuto_[channel];
            if(message.key==66){sostenuto_[channel]=message.value>=64;sostenutoReceived_[channel]=true;}
            for(auto &voice:keys_)if(voice.id && affected(scope,voice.channel)){
                if(message.key==66){if(!sostenuto_[channel])voice.sostenuto=false;else if(capture && !voice.released)voice.sostenuto=true;}
                if(message.key==64 || message.key==66){if(voice.released && !heldByPedal(voice))releaseKey(voice,sink);}
                else if(message.key==120 || !heldByPedal(voice))releaseKey(voice,sink);
                else {if(!voice.released && physicalRelease)physicalRelease({voice.id,voice.key,0,false,voice.channel});releasePhysicalKey(voice);}
            }
        }
    }
};
} // namespace cw
