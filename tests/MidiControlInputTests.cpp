// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiControlInput.h"
#include <iostream>
#include <limits>

namespace {
void check(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}
template <class F> void rejects(F &&action) {
    bool rejected = false;
    try { action(); } catch (const std::exception &) { rejected = true; }
    check(rejected, "Invalid controller input was accepted");
}
void select(cw::MidiControlInput &input, unsigned channel, unsigned parameter) {
    check(!input.consume({176 | channel, 101, parameter >> 7}), "RPN MSB was consumed");
    check(!input.consume({176 | channel, 100, parameter & 127}), "RPN LSB was consumed");
}
void zone(cw::MidiControlInput &input, unsigned channel, unsigned members) {
    select(input, channel, 6);
    check(input.consume({176 | channel, 6, members}), "MPE configuration was not consumed");
}
void relativePitchSensitivity(unsigned manager) {
    cw::MidiControlInput input;
    cw::MidiPerformance performance;
    const unsigned first=manager==0?1:14,second=manager==0?2:13,outside=7;
    std::array<double,128> pitches{};
    std::array<double,16> masters{};
    unsigned pitchUpdates=0;
    const auto notes=[](cw::MidiAction){};
    const auto expression=[&](cw::MidiExpression event){
        if(event.pitch){pitches[event.key]=event.pitchCents;++pitchUpdates;}
    };
    const auto masterPitch=[&](unsigned source,double cents){masters[source]=cents;};
    const auto send=[&](cw::MidiMessage message){performance.dispatch(message,notes,expression,{},masterPitch);};
    const auto cc=[&](unsigned channel,unsigned key,unsigned value,bool translated){
        const cw::MidiMessage message{176|channel,key,value};
        check(performance.translatesController(message)==translated && input.consume(message)==translated,
              "Relative sensitivity leaked into raw input or swallowed an unrelated controller");
        if(key==96 || key==97){
            const auto &entry=input.history().back();
            check(entry.message.status==message.status && entry.message.key==key &&
                  entry.message.value==value && entry.consumed==translated,
                  "Relative sensitivity changed the original receipt");
        }
        send(message);
    };
    const auto rpn=[&](unsigned channel,unsigned parameter){
        cc(channel,101,parameter>>7,false);cc(channel,100,parameter&127,false);
    };

    rpn(manager,6);cc(manager,6,2,true);
    rpn(manager,0);cc(manager,38,99,true);
    for(unsigned channel:{manager,first,second,outside})send({224|channel,0,96});
    send({144|first,69,100});send({144|second,71,100});send({144|outside,72,100});
    cc(manager,96,127,true);
    check(masters[first]==150 && masters[second]==150 && pitches[69]==2550 &&
          pitches[71]==2550 && pitches[72]==100,"Manager increment failed cent carry or source scoping");
    cc(manager,97,42,true);
    check(masters[first]==149.5 && pitches[69]==2549.5,"Manager decrement failed cent borrow");

    rpn(first,0);cc(first,38,99,true);
    cc(manager,64,127,true);send({128|first,69,0});send({144|first,70,100});
    cc(first,96,9,true);
    check(pitches[69]==2599 && pitches[70]==2599.5 && pitches[71]==2599.5 &&
          masters[first]==149.5,"Member increment failed zone sharing or moved a pedal-held tail");
    cc(first,97,0,true);
    check(pitches[70]==2599 && pitches[71]==2599 && !input.hasUnsupportedMpeRaw(),
          "Member decrement failed to restore held pitches or became raw MPE state");

    cc(manager,6,96,true);
    auto updates=pitchUpdates;
    cc(manager,96,127,true);
    check(masters[first]==4849.5 && pitchUpdates==updates,"MPE sensitivity exceeded its upper bound");
    cc(manager,6,0,true);cc(manager,38,0,true);
    updates=pitchUpdates;
    cc(manager,97,127,true);
    check(masters[first]==0 && pitchUpdates==updates,"MPE sensitivity fell below zero");

    cc(outside,96,55,false);
    rpn(outside,0);cc(outside,6,127,true);cc(outside,38,99,true);
    updates=pitchUpdates;
    cc(outside,96,0,true);
    check(pitches[72]==6399.5 && pitchUpdates==updates,"Ordinary sensitivity exceeded its upper bound");
    cc(outside,97,127,true);
    check(pitches[72]==6399,"Ordinary decrement did not apply exactly one cent");

    cc(first,99,1,false);cc(first,98,0,false);cc(first,96,127,false);
    rpn(first,1);cc(first,97,0,false);
    rpn(first,16383);cc(first,96,0,false);
    rpn(manager,6);cc(manager,96,0,false);
    check(pitches[70]==2449.5 && pitches[71]==2449.5 && masters[first]==0 &&
          (manager==0?performance.lowerZoneMembers():performance.upperZoneMembers())==2,
          "Unrelated relative data changed sensitivity or reconfigured the zone");
}
}

int main() { try {
    cw::MidiControlInput input;
    check(input.history().empty() && !input.hasRaw(), "Input history was not initially empty");
    for (unsigned channel = 0; channel < 16; ++channel) {
        for (unsigned cc = 0; cc < 128; ++cc) {
            const unsigned value = (cc + channel) % 128;
            const bool translated = cc == 64 || cc == 66 || cc == 74 || cc == 123;
            check(input.consume({176 | channel, cc, value}) == translated, "CC classification or channel isolation failed");
            const auto &entry = input.history().back();
            check(entry.message.status == (176 | channel) && entry.message.key == cc &&
                  entry.message.value == value && entry.consumed == translated,
                  "Input history changed original bytes or classification");
        }
    }
    check(input.history().size() == 2048 && input.hasRaw() && !input.hasUnsupportedMpeRaw(),
          "Ordinary CC history has incorrect size or MPE limitation");
    input.reset();
    for (unsigned cc : {64u, 66u, 74u, 123u}) check(input.consume({176, cc, 127}), "Translated CC became raw");
    check(!input.hasRaw(), "Consumed-only history was marked raw");
    for (unsigned cc : {120u, 121u}) check(!input.consume({176, cc, 0}), "Audio kill/reset was incorrectly consumed");

    input.reset();
    select(input, 2, 0);
    check(input.consume({178, 6, 48}) && input.consume({178, 38, 50}), "Pitch bend range data remained raw");
    check(!input.consume({179, 6, 12}), "RPN selectors leaked between source channels");
    check(!input.consume({178, 99, 1}) && !input.consume({178, 6, 12}), "NRPN MSB did not cancel RPN");
    select(input, 2, 0);
    input.consume({178, 98, 1});
    check(!input.consume({178, 38, 10}), "NRPN LSB did not cancel RPN");
    select(input, 2, 1);
    check(!input.consume({178, 6, 64}) && !input.consume({178, 38, 0}), "Unknown RPN data was lost");
    select(input, 2, 16383);
    check(!input.consume({178, 6, 1}), "Null RPN consumed Data Entry");
    select(input, 2, 0);
    input.consume({178, 121, 0});
    check(!input.consume({178, 6, 1}), "Reset All Controllers did not clear RPN selector");
    relativePitchSensitivity(0);
    relativePitchSensitivity(15);

    input.reset();
    zone(input, 0, 5);
    check(input.lowerZoneMembers() == 5 && !input.hasUnsupportedMpeRaw(), "MPE negotiation alone marked unsupported raw controls");
    check(input.consume({176,66,127}) && input.consume({177,66,127}) && input.consume({176,66,0}), "Sostenuto duration translation remained raw");
    check(!input.hasUnsupportedMpeRaw(), "Consumed MPE sostenuto falsely marked unsupported raw control");
    check(input.consume({176, 38, 0}), "MPE Data Entry LSB was not consumed");
    zone(input, 15, 12);
    check(input.lowerZoneMembers() == 2 && input.upperZoneMembers() == 12, "MPE overlap was not reduced");
    zone(input, 0, 16);
    check(input.lowerZoneMembers() == 2, "Invalid MPE zone size was accepted");
    zone(input, 4, 5);
    check(input.lowerZoneMembers() == 2 && input.upperZoneMembers() == 12, "Member configured a manager zone");
    input.consume({176, 1, 100});
    check(input.hasUnsupportedMpeRaw(), "MPE raw manager controller limitation was hidden");
    check(input.history().back().message.status == 176, "MPE control source was silently expanded");

    input.reset();
    input.consume({177, 11, 96});
    zone(input, 0, 3);
    check(input.hasUnsupportedMpeRaw(), "Pre-configuration MPE controller state was not detected");
    input.reset();
    zone(input, 0, 3);
    select(input, 1, 0);
    input.consume({177, 121, 0});
    check(input.consume({177, 6, 24}), "Ignored MPE member reset cleared its selector");
    input.consume({176, 121, 0});
    check(!input.consume({177, 6, 24}), "MPE manager reset did not clear member selectors");

    for(unsigned manager : {0u,15u}) {
        input.reset();
        cw::MidiPerformance performance;
        const auto member=manager==0?1u:14u;
        const auto outside=manager==0?14u:1u;
        for(const cw::MidiMessage message : {cw::MidiMessage{176|manager,101,0},{176|manager,100,6},{176|manager,6,2}}) {
            input.consume(message);
            performance.dispatch(message,[](cw::MidiAction){});
        }
        unsigned releases=0;
        const auto notes=[&](cw::MidiAction event){if(!event.on)++releases;};
        performance.dispatch({144|member,69,100},notes);
        performance.dispatch({144|outside,72,100},notes);
        for(unsigned controller : {124u,125u}) {
            const auto previousReleases=releases;
            for(unsigned channel : {manager,member}) {
                const cw::MidiMessage ignored{176|channel,controller,0};
                check(input.consume(ignored) && performance.translatesController(ignored),
                      "MPE Omni control reached raw controller playback");
                performance.dispatch(ignored,notes);
                const auto &receipt=input.history().back();
                check(receipt.consumed && receipt.message.status==ignored.status &&
                      receipt.message.key==controller && !input.hasUnsupportedMpeRaw(),
                      "MPE Omni control lost its original receipt");
                check(releases==previousReleases && performance.voices()==2,"MPE Omni control released a held voice");
            }
            const cw::MidiMessage ordinary{176|outside,controller,0};
            check(!input.consume(ordinary) && !performance.translatesController(ordinary),
                  "Ordinary MIDI Omni control was swallowed");
            performance.dispatch(ordinary,notes);
            check(releases==previousReleases+1 && performance.voices()==1,
                  "Ordinary MIDI Omni control did not release only its own voice");
            if(controller==124)performance.dispatch({144|outside,72,100},notes);
        }
        input.reset();
        zone(input,manager,2);
        const auto basic=manager==0?1u:13u;
        const auto other=manager==0?2u:14u;
        for(unsigned controller : {126u,127u}) {
            const auto value=controller==126?2u:0u;
            for(unsigned channel : {manager,other}) {
                const cw::MidiMessage ignored{176|channel,controller,value};
                check(input.consume(ignored) && performance.translatesController(ignored),
                      "MPE mode command from a non-basic channel reached the receiver");
                const auto &receipt=input.history().back();
                check(receipt.message.status==ignored.status && receipt.message.key==controller &&
                      receipt.message.value==value && receipt.consumed,
                      "Ignored MPE mode command lost its source bytes");
            }
            for(unsigned channel : {basic,outside}) {
                const cw::MidiMessage forwarded{176|channel,controller,value};
                check(!input.consume(forwarded) && !performance.translatesController(forwarded),
                      "Basic-channel or ordinary MIDI mode command was consumed");
            }
        }

        input.reset();
        zone(input,manager,2);
        for(unsigned controller : {120u,121u}) {
            const cw::MidiMessage ignored{176|member,controller,0};
            check(input.consume(ignored) && performance.translatesController(ignored),"MPE member reset leaked into raw controller playback");
            const auto &receipt=input.history().back();
            check(receipt.consumed && receipt.message.status==ignored.status && receipt.message.key==controller &&
                  !input.hasUnsupportedMpeRaw(),"Ignored MPE member reset lost its raw receipt or marked unsupported state");
        }
        for(unsigned channel : {manager,outside})for(unsigned controller : {120u,121u}) {
            const cw::MidiMessage forwarded{176|channel,controller,0};
            check(!input.consume(forwarded) && !performance.translatesController(forwarded),"Zone or ordinary reset was swallowed");
        }
    }
    for(bool upper:{false,true}){
        cw::MidiControlInput patches;
        cw::MidiPerformance performance;
        const unsigned manager=upper?15:0,member=upper?14:2,basic=upper?13:1,outside=7;
        const auto send=[&](cw::MidiMessage message,bool consumed){
            check(patches.consume(message)==consumed && performance.translatesController(message)==consumed,
                  "MPE patch selection routing differs from the expected mode");
            performance.dispatch(message,[](cw::MidiAction){});
        };
        const auto configure=[&](unsigned count){
            send({176|manager,101,0},false);
            send({176|manager,100,6},false);
            send({176|manager,6,count},true);
        };
        const auto patch=[&](unsigned source,bool consumed,unsigned program){
            send({176|source,0,1},consumed);
            send({176|source,32,0},consumed);
            send({192|source,program,0},consumed);
        };
        configure(2);
        patches.resetControllers();
        patch(member,true,2);
        check(!patches.hasRaw() && !patches.hasUnsupportedMpeRaw(),"Ignored MPE patches polluted controller history");
        patch(manager,false,3);
        patch(outside,false,4);
        send({176|member,126,2},true);
        patch(member,true,5);
        send({176|basic,126,2},false);
        patch(member,false,6);
        send({176|basic,127,1},true);
        patch(member,false,7);
        send({176|basic,127,0},false);
        patch(member,true,8);
        const auto projected=patches.panicHistory().nativeProjection();
        unsigned programs=0;
        for(const auto &entry:projected.history())if((entry.message.status&240)==192){
            const auto program=entry.message.key;
            check(entry.consumed==(program==2 || program==5 || program==8),
                  "Panic changed an earlier MPE Program decision");
            ++programs;
        }
        check(programs==7,"Panic discarded original Program receipts");
        send({176|basic,126,2},false);
        configure(0);
        configure(2);
        patch(member,true,9);
    }

    input.reset();
    select(input, 1, 0);
    zone(input, 0, 3);
    check(!input.consume({177, 6, 24}), "MPE owner change did not reset member selector");

    // Exercise selector transitions against the note/expression interpreter to
    // keep MPE zone negotiation consistent across the two consumers.
    input.reset();
    cw::MidiPerformance performance;
    for (const cw::MidiMessage message : {
             cw::MidiMessage{176, 101, 0}, {176, 100, 6}, {176, 6, 6},
             {191, 101, 0}, {191, 100, 6}, {191, 6, 11}, {191, 6, 16},
             {176, 101, 0}, {176, 100, 6}, {176, 6, 15}, {176, 6, 0}}) {
        input.consume(message);
        performance.dispatch(message, [](cw::MidiAction) {});
        check(input.lowerZoneMembers() == performance.lowerZoneMembers() &&
              input.upperZoneMembers() == performance.upperZoneMembers(), "MPE parser and performance zone state diverged");
    }

    input.reset();zone(input,0,3);input.consume({176,7,20});input.resetControllers();
    check(input.lowerZoneMembers()==3 && !input.hasRaw() && !input.hasUnsupportedMpeRaw(),"Panic lost zones or retained raw controller state");
    cw::MidiPerformance chased;for(const auto &entry:input.history()){check(entry.consumed,"Synthetic Panic zone prefix was not consumed");chased.dispatch(entry.message,[](cw::MidiAction){});}
    check(chased.lowerZoneMembers()==3,"Panic prefix failed to restore manager routing");
    input.reset();zone(input,0,1);input.consume({176,0,1});input.consume({192,1,0});zone(input,0,3);
    input.resetControllers();
    const auto pc=std::find_if(input.history().begin(),input.history().end(),[](const auto &e){return (e.message.status&240)==192;});
    check(pc!=input.history().end() && pc->targets==3,"Panic changed historical MPE receivers");
    input.resetControllers();
    const auto again=std::find_if(input.history().begin(),input.history().end(),[](const auto &e){return (e.message.status&240)==192;});
    check(again!=input.history().end() && again->targets==3,"Repeated Panic re-expanded historical receivers");
    input.reset();zone(input,0,3);
    while(input.history().size()<cw::MidiControlInput::capacity)input.consume({192,0,0});
    const auto full=input.history();rejects([&]{input.resetControllers();});
    check(input.history().size()==full.size() && input.lowerZoneMembers()==3,"Failed Panic changed input state");
    for(std::size_t i=0;i<full.size();++i)check(input.history()[i].message.status==full[i].message.status && input.history()[i].message.key==full[i].message.key && input.history()[i].message.value==full[i].message.value && input.history()[i].consumed==full[i].consumed && input.history()[i].targets==full[i].targets,"Failed Panic modified retained bytes");
    input.reset();
    select(input, 7, 0);
    const auto count = input.history().size();
    for (const cw::MidiMessage invalid : {
             cw::MidiMessage{144, 60, 127}, {175, 1, 0}, {208, 1, 0},
             {439, 1, 0}, {176, 128, 0}, {176, 1, 128},
             {std::numeric_limits<unsigned>::max(), 1, 0}})
        rejects([&] { input.consume(invalid); });
    check(input.history().size() == count && input.consume({183, 6, 48}), "Rejected input mutated history or selectors");
    while (input.history().size() < cw::MidiControlInput::capacity)
        input.consume({176, 74, 64});
    rejects([&] { input.consume({176, 101, 0}); });
    check(input.history().size() == cw::MidiControlInput::capacity, "Overflow changed input history");
    input.reset();
    check(input.history().empty() && !input.hasRaw() && !input.hasUnsupportedMpeRaw() &&
          input.lowerZoneMembers() == 0 && input.upperZoneMembers() == 0 && !input.consume({183, 6, 48}),
          "Device reset retained controller or selector state");
    std::cout << "PASS CC input policy: original bytes/order, consumed controls, channel-local RPN/NRPN, relative bend sensitivity, MPE limits and reset, invalid input and capacity\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}}
