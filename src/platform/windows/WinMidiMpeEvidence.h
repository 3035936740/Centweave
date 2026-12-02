// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInput.h"
#include <span>

namespace cw {
enum WinMidiMpeAxis : unsigned { MpePitch, MpePressure, MpeBrightness, MpeAxes };

struct WinMidiMpeMemberEvidence {
    unsigned starts=0,releases=0;
    std::array<unsigned,MpeAxes> expressions{},steadyPeers{};
};

struct WinMidiMpeEvidence {
    static constexpr unsigned minimumPeerStabilityMs=25;
    std::array<WinMidiMpeMemberEvidence,16> members{};
    unsigned overlap=0,held=0,collisions=0;

    std::optional<std::array<unsigned,2>> independentPair() const noexcept {
        auto steadyOnAllAxes=[](const WinMidiMpeMemberEvidence &member){
            return member.steadyPeers[MpePitch]&member.steadyPeers[MpePressure]&member.steadyPeers[MpeBrightness];
        };
        for(unsigned first=0;first<members.size();++first){
            const auto peers=steadyOnAllAxes(members[first]);
            for(unsigned second=first+1;second<members.size();++second){
                if((peers&(1u<<second)) && (steadyOnAllAxes(members[second])&(1u<<first)))
                    return std::array{first,second};
            }
        }
        return {};
    }
};

// The diagnostic is for one fixed zone selected on the physical controller.
inline WinMidiMpeEvidence inspectWinMidiMpeInput(std::span<const MidiStampedMessage> messages,
                                                const MpeInputZones &zones,unsigned manager) noexcept {
    struct Gesture {
        std::uint32_t changedAtMs=0;
        unsigned peers=0;
    };
    struct Channel {
        enum : unsigned { noKey=128 };
        unsigned key=noKey;
        std::array<unsigned,MpeAxes> values{8192,0,64};
        std::array<Gesture,MpeAxes> pending{};
    };
    std::array<Channel,16> channels{};
    WinMidiMpeEvidence result;
    for(const auto &event:messages){
        const auto message=decodeMidi(event.packed);
        if(!message)continue;
        // WinMM receipt can lag under load. Only use the driver's clock for
        // the interval, even if the UI or host receives messages in bursts.
        for(unsigned source=0;source<channels.size();++source){
            if(!(result.held&(1u<<source)))continue;
            auto &member=result.members[source];
            for(unsigned axis=0;axis<MpeAxes;++axis){
                auto &gesture=channels[source].pending[axis];
                const auto elapsed=event.driverMillis-gesture.changedAtMs;
                if(!gesture.peers || elapsed<WinMidiMpeEvidence::minimumPeerStabilityMs || elapsed>120000)continue;
                ++member.expressions[axis];
                member.steadyPeers[axis]|=gesture.peers;
                gesture={};
            }
        }
        const unsigned channel=message->status&15,type=message->status&240;
        if(channel==manager || zones.manager(channel)!=int(manager))continue;
        auto &state=channels[channel];
        auto &member=result.members[channel];
        const unsigned bit=1u<<channel;
        if(type==144 && message->value){
            if(state.key!=Channel::noKey)++result.collisions;
            state.key=message->key;
            ++member.starts;
            result.held|=bit;
            if(result.held&~bit)result.overlap|=result.held;
            continue;
        }
        if(type==128 || type==144){
            if(state.key==message->key){
                state.key=Channel::noKey;
                ++member.releases;
                result.held&=~bit;
                state.pending={};
                for(auto &other:channels)for(auto &gesture:other.pending)gesture.peers&=~bit;
            }
            continue;
        }
        unsigned axis=MpeAxes,value=0;
        if(type==224){axis=MpePitch;value=message->key+(message->value<<7);}
        else if(type==208){axis=MpePressure;value=message->key;}
        else if(type==176 && message->key==74){axis=MpeBrightness;value=message->value;}
        if(axis==MpeAxes || state.values[axis]==value)continue;
        state.values[axis]=value;
        unsigned steadyPeers=0;
        for(unsigned peer=0;peer<channels.size();++peer){
            if(peer==channel)continue;
            auto &other=channels[peer];
            other.pending[axis].peers&=~bit;
            if((result.held&(1u<<peer)) && other.values[axis]!=value)steadyPeers|=1u<<peer;
        }
        if(!(result.held&bit))continue;
        auto &gesture=state.pending[axis];
        gesture.peers&=steadyPeers;
        if(!gesture.peers)gesture={event.driverMillis,steadyPeers};
    }
    return result;
}
} // namespace cw
