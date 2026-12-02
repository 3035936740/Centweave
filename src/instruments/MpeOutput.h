// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/MidiCC.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
namespace cw {
inline constexpr unsigned mpeOrdinaryEventCapacity=1024;
inline constexpr unsigned mpeNoteOnAdmission=10;
inline constexpr unsigned mpeNoteOnEventCount(bool deferred) noexcept {
    return deferred?2u:mpeNoteOnAdmission;
}
inline bool validMpeMasterPitch(double cents,bool hostEmulated) noexcept {
    return std::isfinite(cents) && std::abs(cents)<=(hostEmulated?12800.:200.);
}

// One outgoing zone per instrument instance. Channels are zero based.
struct MpeOutputConfig {
    bool upper=false;
    unsigned members=15,bendSemitones=48;
    bool useMidiMpe=false;
    bool valid() const noexcept {return members>=1 && members<=15 && bendSemitones>=1 && bendSemitones<=96;}
    unsigned manager() const noexcept {return upper?15u:0u;}
    int member(unsigned index) const noexcept {return upper?14-int(index):1+int(index);}
    std::optional<unsigned> freeMember(unsigned occupied) const noexcept {
        for(unsigned i=0;i<members;++i){
            const auto channel=unsigned(member(i));
            if(!(occupied&(1u<<channel)))return channel;
        }
        return {};
    }
    std::optional<int> keyForPitch(double semitones) const noexcept {
        if(!std::isfinite(semitones))return {};
        // The lowest and highest keys can still bend outwards.
        const auto key=std::clamp(std::round(semitones),0.,127.);
        if(std::abs(semitones-key)>bendSemitones)return {};
        return int(key);
    }
    std::uint32_t packed() const noexcept {return valid()?(unsigned(upper)|(members<<1)|(bendSemitones<<5)|(unsigned(useMidiMpe)<<12)):0u;}
    static std::optional<MpeOutputConfig> unpack(std::uint32_t value) noexcept {
        MpeOutputConfig result{bool(value&1),unsigned((value>>1)&15),unsigned((value>>5)&127),bool(value&(1u<<12))};
        return result.valid() && result.packed()==value?std::optional<MpeOutputConfig>(result):std::nullopt;
    }
    bool operator==(const MpeOutputConfig &) const=default;
};

struct MpeMidiSelector {
    int rpnMsb=-1,rpnLsb=-1,nrpnMsb=-1,nrpnLsb=-1;
    bool nrpn=false,selected=false;

    void observe(unsigned cc,unsigned value) noexcept {
        if(cc==121)*this={};
        if(cc==99 || cc==98){selected=true;nrpn=true;(cc==99?nrpnMsb:nrpnLsb)=int(value);}
        if(cc==101 || cc==100){selected=true;nrpn=false;(cc==101?rpnMsb:rpnLsb)=int(value);}
    }
    bool blocksInput(unsigned cc) const noexcept {
        return selected && !nrpn && rpnMsb==0 && (rpnLsb==0 || rpnLsb==6) &&
            (cc==6 || cc==38 || cc==96 || cc==97);
    }
};

// Some MIDI receivers bend only keys which are still physically down. Keep
// their Note Off in the host until no zone pedal holds that member.
struct MpeDeferredPedals {
    unsigned pending=0, captured=0;
    bool damper=false,sostenuto=false;
    struct Control {unsigned release=0,choke=0;bool forward=true;};

    unsigned release(unsigned members) noexcept {
        members&=~pending;
        const auto held=damper?members:members&captured;
        pending|=held;
        return members&~held;
    }

    Control control(unsigned channel,unsigned manager,unsigned cc,unsigned value,unsigned active) noexcept {
        const bool zone=channel==manager;
        const auto addressed=active&(zone?0xffffu:1u<<channel);
        if(cc==120){
            pending&=~addressed;
            captured&=~addressed;
            // Dexed's raw All Sound Off chokes every channel.
            return zone?Control{0,addressed,true}:Control{addressed,0,false};
        }
        if(cc>=123)return {release(addressed),0,cc!=123};
        if(cc!=64 && cc!=66 && !(cc==121 && zone))return {};
        if(!zone)return {0,0,false};
        if(cc==64)damper=value>=64;
        if(cc==66){
            const bool down=value>=64;
            if(down && !sostenuto)captured=active&~pending;
            if(!down)captured=0;
            sostenuto=down;
        }
        if(cc==121){damper=false;sostenuto=false;captured=0;}
        const auto ready=damper?0u:pending&~captured;
        pending&=~ready;
        return {ready,0,cc==121};
    }
};

// Opt-in for receivers that keep released voices sensitive to the member's
// pitch and expression. Keep these members out of the key-only note table.
struct MpeDamperMembers {
    static constexpr unsigned damperUp=1, sostenutoUp=2;
    unsigned reserved=0;
    unsigned damperDown=0,sostenutoDown=0,captured=0;

    void release(unsigned member) noexcept {reserved|=(1u<<member)&(damperDown|captured);}
    unsigned resetPedals(unsigned channel,unsigned manager,unsigned cc,bool trackSostenuto) const noexcept {
        if(cc!=121 || (channel!=manager && !trackSostenuto))return 0;
        const auto affected=channel==manager?0xffffu:1u<<channel;
        return ((damperDown&affected)?damperUp:0u)|((sostenutoDown&affected)?sostenutoUp:0u);
    }
    void control(unsigned channel,unsigned manager,unsigned cc,unsigned value,
                 bool trackSostenuto,unsigned active=0) noexcept {
        const auto affected=channel==manager?0xffffu:1u<<channel;
        if(cc==120){
            reserved&=~affected;
            captured&=~affected;
            if(trackSostenuto){
                damperDown&=~affected;
                sostenutoDown&=~affected;
            }
            return;
        }
        if(channel!=manager && !trackSostenuto)return;
        if(cc==64){
            if(value>=64)damperDown|=affected;
            else damperDown&=~affected;
        }else if(cc==66 && trackSostenuto){
            if(value>=64){
                captured|=(active|reserved)&affected&~sostenutoDown;
                sostenutoDown|=affected;
            }else{
                captured&=~affected;
                sostenutoDown&=~affected;
            }
        }else if(cc==121){
            damperDown&=~affected;
            sostenutoDown&=~affected;
            captured&=~affected;
        }
        reserved&=damperDown|captured;
    }
};

struct MpeMidiCcPlan {
    std::array<bool,maxMidiCCBatch> forward{};
    MpeMidiSelector selector;
    bool addressed=false;
    std::size_t eventCount=0;
};

// Input is a validated batch for a non-deferred raw MPE receiver. Count
// ordinary events only, separate from the generated zone setup.
inline MpeMidiCcPlan planMpeMidiCc(std::span<const MidiCCMessage> messages,const MpeOutputConfig &config,
                                  std::optional<unsigned> source,MpeMidiSelector selector,MpeDamperMembers damper,
                                  bool trackDamper,bool trackSostenuto,unsigned activeMembers) noexcept {
    MpeMidiCcPlan plan;
    const auto manager=config.manager();
    for(std::size_t i=0;i<messages.size();++i){
        const auto &message=messages[i];
        if(source && message.channel!=*source)continue;
        plan.addressed=true;
        const auto channel=source?manager:message.channel;
        // Output zone sizing and bend sensitivities are owned by the host.
        const auto cc=message.controller;
        if(!(source && selector.blocksInput(cc))){
            plan.forward[i]=true;
            ++plan.eventCount;
            if(cc==120 || cc>=123){
                const auto affected=channel==manager?0xffffu:1u<<channel;
                const auto ended=activeMembers&affected;
                if(cc>=123){
                    plan.eventCount+=std::popcount(ended);
                    damper.reserved|=ended&(damper.damperDown|damper.captured);
                }
                activeMembers&=~affected;
            }
            if(trackDamper){
                plan.eventCount+=std::popcount(damper.resetPedals(channel,manager,cc,trackSostenuto));
                damper.control(channel,manager,cc,message.value,trackSostenuto,activeMembers);
            }
        }
        if(channel==manager)selector.observe(cc,message.value);
    }
    plan.selector=selector;
    return plan;
}
}
