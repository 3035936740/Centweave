// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/PluginEventClock.h"
#include "plugins/PluginStopPolicy.h"
#include "plugins/DirectPluginReceiver.h"
#include "plugins/PluginLocalContext.h"
#include "plugins/PluginPitchAdjustment.h"
#include "plugins/ClapMidiPitch.h"
#include "core/MidiTuning.h"
#include "plugins/Vst2Mpe.h"
#include "platform/Process.h"
#include "VstDefinitions.h"
#ifdef _WIN32
#include "plugins/NativeEditor.h"
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <miniz.h>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>

namespace cw {
namespace {
using namespace Vst;
constexpr int blockSize=256, maxPorts=32;
constexpr std::size_t maxChunk=60u*1024*1024;

// Serum 1.301 stores its instrument record and auxiliary data in separate zlib
// streams. The final little-endian word is the byte offset of the second one.
// Only alter the tested record layout and retain all other state verbatim.
std::vector<std::uint8_t> serumMpeState(std::span<const std::uint8_t> state,unsigned range) {
    constexpr std::size_t recordSize=33868,mpeEnabled=21524,mpeRange=21527;
    if(state.size()<12 || range<1 || range>96)return {};
    const auto footer=state.last(4);
    const auto split=std::size_t(footer[0])|(std::size_t(footer[1])<<8)|
        (std::size_t(footer[2])<<16)|(std::size_t(footer[3])<<24);
    if(split<8 || split>=state.size()-6 || state[0]!=0x78 || state[split]!=0x78)return {};
    std::array<std::uint8_t,recordSize> record{};
    constexpr auto nativeSize=mz_ulong(recordSize);
    mz_ulong size=nativeSize;
    if(mz_uncompress(record.data(),&size,state.data(),mz_ulong(split))!=MZ_OK || size!=record.size() ||
       record[mpeEnabled]>1 || record[mpeRange]<1 || record[mpeRange]>96)return {};
    if(record[mpeEnabled]==1 && record[mpeRange]==range)return {state.begin(),state.end()};
    record[mpeEnabled]=1;
    record[mpeRange]=std::uint8_t(range);
    mz_ulong packed=mz_compressBound(nativeSize);
    std::vector<std::uint8_t> result(packed);
    if(mz_compress2(result.data(),&packed,record.data(),nativeSize,MZ_BEST_SPEED)!=MZ_OK)return {};
    result.resize(packed);
    result.insert(result.end(),state.begin()+split,state.end()-4);
    for(unsigned byte=0;byte<4;++byte)result.push_back(std::uint8_t(packed>>(byte*8)));
    return result;
}

class LegacyInstrument : public IInstrument, public PluginPitchReceiver {
    static constexpr int pianoteq9Id=0x50743971;
    struct Voice {
        unsigned channel,key;
        double pitch;
        unsigned wheel;
        MpeBendMotion motion{};
    };
    const std::thread::id ownerThread_=std::this_thread::get_id();
#ifdef _WIN64
    DirectPluginThread *const creationOwner_=DirectPluginThread::current();
#endif
    SharedLibrary module_;
    AEffect *effect_=nullptr;
    double rate_;
    int inputs_=0,outputs_=0,lastFrames_=0;
    bool active_=false,mainsOn_=false,processing_=false,offline_=false;
    std::atomic<bool> editorOpened_{false};
    unsigned channel_=0;
    bool scopedMidi_=false;
    bool perChannelPitch_=false,optionalChannelPitch_=false;
    bool serumMpe_=false;
    enum class MagicalBuild {None,V100,V110};
    MagicalBuild magicalBuild_=MagicalBuild::None;
    bool magical8bit() const noexcept {return magicalBuild_!=MagicalBuild::None;}
    int bendParameter() const noexcept {return magicalBuild_==MagicalBuild::V100?12:13;}
    std::atomic<unsigned> magicalRange_{2};
    void cacheBendRange(int index,double value) noexcept {
        if(magical8bit() && index==bendParameter() && value>=0 && value<=1)
            magicalRange_.store(unsigned(std::lround(value*24)),std::memory_order_relaxed);
    }
    void readMagicalBendRange(){
        if(magical8bit())cacheBendRange(bendParameter(),effect_->getParameter(effect_,bendParameter()));
    }
    bool serumHasNoteHistory_=false,discardSerumRelease_=false;
    int serumQuietFrames_=0;
    Vst2MpeMembers pitchMembers_;
    SerumVelocityGain serumVelocity_;
    bool pianoteqPitch_=false,pianoteq9_=false;
    std::optional<PluginTransportSound> transportSound_;
    MpeOutputConfig pitchZone_{false,15,2,true};
    double bendDown_=2.,bendUp_=2.;
    std::optional<double> pianoteqWideBend_;
    unsigned pianoteqWideChannels_=0;
    MpeDamperMembers pedalMembers_;
    MpeMidiSelector controllerSelector_;
    ClapMidiPitch sharedPitch_;
    double masterCents_=0.;
    std::recursive_mutex sdk_;
    // Only announce actual contention. The processor takes the same SDK
    // lock as before and never waits for a separate UI acknowledgement.
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    std::atomic<unsigned> processorWaiters_{0};
    std::unique_lock<std::recursive_mutex> lockProcessor(){
        std::unique_lock lock(sdk_,std::try_to_lock);
        if(!lock){
            struct Request {
                std::atomic<unsigned> &count;
                explicit Request(std::atomic<unsigned> &n):count(n){count.fetch_add(1,std::memory_order_acq_rel);}
                ~Request(){count.fetch_sub(1,std::memory_order_release);}
            } request{processorWaiters_};
            lock.lock();
        }
        return lock;
    }
    std::atomic<bool> dirty_=false;
    // Only the parameter panel reuses these titles. Saving a patch, loading
    // controls, and every displayed value still query the receiver itself.
    std::vector<std::string> displayNames_;
    std::atomic<bool> displayNamesDirty_=false;
    bool programQueued_=false;
    PluginEditEvents edits_;
    std::atomic_flag writingEdit_=ATOMIC_FLAG_INIT;
    PluginEventClock eventClock_;
    struct LatchedValue {std::uint32_t guard;float value;};
    static_assert(std::atomic<LatchedValue>::is_always_lock_free);
    enum class ParameterRole : std::uint8_t { Unknown, Control, MemberWheel };
    struct ParameterEdit {
        std::atomic<bool> touching{false};
        std::atomic<ParameterRole> role{ParameterRole::Unknown};
        std::atomic<LatchedValue> latch{LatchedValue{}};
    };
    std::unique_ptr<ParameterEdit[]> parameterEdits_;
    std::optional<PluginEditEvent> unclassifiedEdit_; // Queue consumer only.
    std::atomic<std::uint32_t> pendingRole_{UINT32_MAX};
    std::atomic<std::uint32_t> editCount_{0},editorGuard_{0};
    std::atomic<std::uint32_t *> sharedEditorGuard_{nullptr};
    std::uint32_t curveGuard() const noexcept {
        if(auto *shared=sharedEditorGuard_.load(std::memory_order_acquire))
            return std::atomic_ref(*shared).load(std::memory_order_acquire);
        return editorGuard_.load(std::memory_order_acquire);
    }
    std::optional<float> latchedValue(std::uint32_t id,std::uint32_t guard) const noexcept {
        if(!isLatchGuard(guard) || id>=editCount_.load(std::memory_order_acquire))return {};
        if(parameterEdits_[id].role.load(std::memory_order_acquire)==ParameterRole::MemberWheel)return {};
        const auto edit=parameterEdits_[id].latch.load(std::memory_order_acquire);
        if(edit.guard!=guard)return {};
        return edit.value;
    }
    // A synchronous response to setParameter or MIDI is not an editor move.
    // Scope this to the calling thread and instance so a concurrent editor
    // can still publish a gesture while its processor consumes host input.
    struct HostInput {
        inline static thread_local const LegacyInstrument *source=nullptr;
        const LegacyInstrument *previous=source;
        explicit HostInput(const LegacyInstrument *self,bool enabled=true) noexcept {if(enabled)source=self;}
        ~HostInput(){source=previous;}
    };
    bool parameterPending_=false; // sdk_ protects the next process call too.
    VstTimeInfo time_{};
    using VoiceMap=std::unordered_map<std::uint64_t,Voice>;
    VoiceMap voices_;
    // Keep the original hash table and its MIDI traversal order. A zone
    // admits at most 15 simultaneous members, even with pedal reservations.
    // Reuse its nodes without limiting the shared-wheel or MTS note tables.
    std::array<VoiceMap::node_type,15> memberNodes_;
    std::size_t membersInUse_=0;
    void addMember(std::uint64_t id,const Voice &voice){
        // acquire() found a free member and noteOn already checked the ID.
        auto &node=memberNodes_[membersInUse_++];
        node.key()=id;
        node.mapped()=voice;
        voices_.insert(std::move(node));
    }
    void removeMember(VoiceMap::iterator it){
        memberNodes_[--membersInUse_]=voices_.extract(it);
    }
    // A host-pitch copy is strictly monophonic. Keep its one lease inline
    // instead of allocating/freeing unordered_map nodes on the audio owner.
    std::uint64_t privateId_=0;
    unsigned privateChannel_=0,privateKey_=0;
    std::array<VstMidiEvent,VstEvents::MAX_EVENTS> midi_{};
    VstEvents events_{};
    // VST reads both pointers during effProcessEvents, after noteOn returns.
    std::array<VstMidiSysexEvent,VstEvents::MAX_EVENTS> tuningEvents_{};
    std::array<mts::Message,VstEvents::MAX_EVENTS> tuningData_{};
    bool tuneKey(unsigned key,double pitch) {
        const auto value=mts::pitchValue(pitch);
        if(!value || !availableEvents())return false;
        auto &data=tuningData_[events_.numEvents];
        data=mts::tune(key,*value);
        auto &event=tuningEvents_[events_.numEvents];
        event={};event.type=kVstSysExType;event.byteSize=sizeof(event);
        event.dumpBytes=int(data.size());event.sysexDump=reinterpret_cast<const std::byte *>(data.data());
        events_.events[events_.numEvents++]=&event;
        return true;
    }
    std::array<std::array<float,blockSize>,maxPorts> input_{},output_{};
    std::array<std::array<float,blockSize*2>,maxPorts/2> rendered_{};
    std::array<float *,maxPorts> inputPointers_{},outputPointers_{};
    std::array<const float *,maxPorts/2> source_{};
#ifdef _WIN32
    NativeEditor editor_;
    int editorWidth_=640,editorHeight_=480;
    std::atomic<std::uint32_t> editorSizeRequest_=0;
#endif

    intptr_t call(VstOpcodeToPlugin opcode,int index=0,intptr_t value=0,void *ptr=nullptr,float opt=0) {
        return effect_->dispatcher(effect_,opcode,index,value,ptr,opt);
    }
    void pushEdit(PluginEditKind kind,std::uint32_t id,double value=0.) noexcept {
        if(HostInput::source==this || id>=editCount_.load(std::memory_order_acquire))return;
        auto &edit=parameterEdits_[id];
        if(edit.role.load(std::memory_order_acquire)==ParameterRole::MemberWheel)return;
        if(kind==PluginEditKind::Value){
            const auto guard=curveGuard();
            if(isLatchGuard(guard))edit.latch.store({guard,float(value)},std::memory_order_release);
            dirty_.store(true,std::memory_order_release);
        }else edit.touching.store(kind==PluginEditKind::Begin,std::memory_order_release);
        const auto stamp=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        PluginEditEvent event{kind,id,value,stamp};
        event.projectFrame=eventClock_.frameAt(stamp);
        // Legacy plugins can report edits during both GUI dispatch and audio
        // processing. Keep the queue's single writer contract without waiting
        // on either SDK callback. Contention is reported like a full queue.
        if(writingEdit_.test_and_set(std::memory_order_acquire)){
            edits_.markOverflow();
            return;
        }
        edits_.push(event);
        writingEdit_.clear(std::memory_order_release);
    }
#ifdef _WIN64
    // Direct receivers bind and retire on their SDK owner, in either order.
    // During another entry point we can identify them by effect address alone.
    struct OwnerEffect {
        inline static thread_local OwnerEffect *first=nullptr;
        OwnerEffect *next=nullptr;
        LegacyInstrument *receiver=nullptr;
        void bind(LegacyInstrument *self) noexcept {receiver=self;next=std::exchange(first,this);}
        ~OwnerEffect(){
            if(!receiver)return;
            auto **slot=&first;
            while(*slot && *slot!=this)slot=&(*slot)->next;
            if(*slot)*slot=next;
        }
    } ownerEffect_;
#endif
    static LegacyInstrument *&constructing() noexcept { static thread_local LegacyInstrument *instrument=nullptr; return instrument; }
    static intptr_t VSTCALLBACK host(AEffect *effect,VstOpcodeToHost opcode,int32 index,intptr_t value,void *ptr,float opt) {
        auto *self=constructing();
#ifdef _WIN64
        // VSTPluginMain can pump a sibling's editor. The new effect's host
        // field may still be uninitialized, so never inspect it during entry.
        if(self && effect){
            for(auto *bound=OwnerEffect::first;bound;bound=bound->next)
                if(bound->receiver->effect_==effect){self=bound->receiver;break;}
        }
#endif
        if(!self && effect)self=static_cast<LegacyInstrument *>(effect->reservedForHost1);
        switch(opcode) {
        case audioMasterVersion:return kVstVersion;
        case audioMasterGetSampleRate:return self?static_cast<intptr_t>(self->rate_):48000;
        case audioMasterGetBlockSize:return blockSize;
        case audioMasterGetVendorString:if(ptr)std::memcpy(ptr,"BingAlpha",10);return 1;
        case audioMasterGetProductString:if(ptr)std::memcpy(ptr,"Centweave",10);return 1;
        case audioMasterGetVendorVersion:return 1;
        case audioMasterGetCurrentProcessLevel:return self && self->offline_?4:2;
        case audioMasterGetTime:return self?reinterpret_cast<intptr_t>(&self->time_):0;
        case audioMasterCanDo:
            if(!ptr)return 0;
            for(const char *name:{"sendVstEvents","sendVstMidiEvent","sendVstTimeInfo","MPE"
#ifdef _WIN32
                    ,"sizeWindow"
#endif
                })if(std::strcmp(static_cast<const char *>(ptr),name)==0)return 1;
            return 0;
        case audioMasterUpdateDisplay:
            if(self)self->displayNamesDirty_.store(true,std::memory_order_release);
            return self?1:0;
        case audioMasterAutomate:
            if(self && index>=0 && std::isfinite(opt) && opt>=0 && opt<=1){
                self->cacheBendRange(index,opt);
                self->pushEdit(PluginEditKind::Value,std::uint32_t(index),opt);
            }
            return 0;
        case audioMasterBeginEdit:
        case audioMasterEndEdit:
            if(!self || std::uint32_t(index)>=self->editCount_.load(std::memory_order_acquire))return 0;
            self->pushEdit(opcode==audioMasterBeginEdit?PluginEditKind::Begin:PluginEditKind::End,
                           std::uint32_t(index));
            return 1;
#ifdef _WIN32
        case audioMasterSizeWindow:
            if(self && index>0 && index<=8192 && value>0 && value<=8192){
                self->editorSizeRequest_.store((std::uint32_t(index)<<16)|std::uint32_t(value),std::memory_order_release);
                return 1;
            }
            return 0;
#endif
        default:return 0;
        }
    }
    bool queue(unsigned status,unsigned data1,unsigned data2=0){
        if(events_.numEvents>=int(midi_.size()))return false;
        auto &event=midi_[events_.numEvents];
        event={};event.type=kVstMidiType;event.byteSize=sizeof(VstMidiEvent);
        event.midiData={std::byte(status),std::byte(data1),std::byte(data2),std::byte{0}};
        events_.events[events_.numEvents++]=&event;
        return true;
    }
    std::size_t availableEvents() const noexcept {return midi_.size()-events_.numEvents;}
    static double midiPitch(double hz) {return 69.+12.*std::log2(hz/440.);}
    unsigned activeMembers() const noexcept {
        unsigned result=0;
        for(const auto &[id,voice]:voices_)result|=1u<<voice.channel;
        return result;
    }
    unsigned channelWheel(double offset) const noexcept {
        const double range=magical8bit()?magicalRange_.load(std::memory_order_relaxed):
            pianoteqPitch_?(offset<0?bendDown_:bendUp_):double(pitchZone_.bendSemitones);
        if(!range)return 8192;
        return unsigned(std::clamp(std::lround(8192.+8192.*std::clamp(offset/range,-1.,1.)),0l,16383l));
    }
    bool queueWheel(unsigned channel,unsigned value) {
        // The shared bend allocator and worker proxy both use logical wheel
        // values. Apply the measured scale only at the final MIDI boundary.
        if(!perChannelPitch_)value=unsigned(pitchAdjustment_.wheel(int(value)));
        return queue(0xe0|channel,value&127,value>>7);
    }
    void retuneMember(Voice &voice) {
        const double request=voice.pitch+masterCents_/100.-voice.key;
        if(serumMpe_ && pitchAdjustment_.centreLossCents>0){
            auto motion=voice.motion;
            if(!motion.advance(request,pitchZone_.bendSemitones))return;
            const auto wheel=channelWheel(pitchAdjustment_.offsetForMotion(request,motion.direction));
            if(wheel!=voice.wheel && !queueWheel(voice.channel,wheel))return;
            voice.wheel=wheel;
            voice.motion=motion;
            return;
        }
        const auto wheel=channelWheel(pitchAdjustment_.offset(request));
        if(wheel!=voice.wheel && queueWheel(voice.channel,wheel))voice.wheel=wheel;
    }
    void renderPianoteqBends() {
        // Pianoteq's pitch parameter reaches ±24 semitones. It updates all
        // channels together, so reapply the other voices' own MIDI bends in
        // the same block whenever that parameter changes.
        const Voice *wide=nullptr;
        double wideOffset=0.;
        for(const auto &[id,voice]:voices_){
            const auto offset=voice.pitch+masterCents_/100.-voice.key;
            if((offset < -bendDown_ || offset > bendUp_) &&
               (!wide || std::abs(offset)>std::abs(wideOffset) ||
                (std::abs(offset)==std::abs(wideOffset) && voice.channel<wide->channel))){
                wide=&voice;
                wideOffset=offset;
            }
        }
        const bool changed=wide && pianoteqWideBend_!=wideOffset;
        if(changed){
            const HostInput input(this);
            parameterPending_=true;
            effect_->setParameter(effect_,2,float(.5+std::clamp(wideOffset,-24.,24.)/48.));
            pianoteqWideBend_=wideOffset;
        }
        unsigned wideChannels=0;
        for(auto &[id,voice]:voices_){
            const auto bit=1u<<voice.channel;
            if(wide && voice.pitch+masterCents_/100.-voice.key==wideOffset){
                wideChannels|=bit;
                continue;
            }
            const auto wheel=channelWheel(pitchAdjustment_.offset(voice.pitch+masterCents_/100.-voice.key));
            if((changed || (pianoteqWideChannels_&bit) || wheel!=voice.wheel) &&
               queueWheel(voice.channel,wheel))voice.wheel=wheel;
        }
        pianoteqWideChannels_=wideChannels;
        if(!wide)pianoteqWideBend_.reset();
    }
    bool sendChannelPitchCC(std::span<const MidiCCMessage> messages) {
        const auto manager=pitchZone_.manager();
        auto selector=controllerSelector_;
        std::size_t cost=0;
        for(const auto &message:messages){
            if(scopedMidi_ && message.channel!=channel_)continue;
            const auto channel=scopedMidi_?manager:message.channel;
            if(channel==manager && selector.blocksInput(message.controller))continue;
            cost+=channel==manager?pitchZone_.members+1:1;
            if(message.controller==121)cost+=voices_.size();
            if(channel==manager)selector.observe(message.controller,message.value);
        }
        if(cost>availableEvents())return false;
        for(const auto &message:messages){
            if(scopedMidi_ && message.channel!=channel_)continue;
            const auto channel=scopedMidi_?manager:message.channel;
            const auto cc=message.controller;
            if(channel==manager && controllerSelector_.blocksInput(cc))continue;
            queue(0xb0|channel,cc,message.value);
            if(channel==manager){
                controllerSelector_.observe(cc,message.value);
                for(unsigned i=0;i<pitchZone_.members;++i)
                    queue(0xb0|unsigned(pitchZone_.member(i)),cc,message.value);
            }
            pedalMembers_.control(channel,manager,cc,message.value,true,activeMembers());
            if(cc==120 || cc>=123){
                for(auto it=voices_.begin();it!=voices_.end();){
                    if(channel!=manager && it->second.channel!=channel){++it;continue;}
                    if(cc>=123)pedalMembers_.release(it->second.channel);
                    removeMember(it++);
                }
            }
            if(cc==121)for(const auto &[id,voice]:voices_)
                if(channel==manager || voice.channel==channel)queueWheel(voice.channel,voice.wheel);
        }
        return true;
    }
    void processEnabled(bool on){
        if(on==processing_)return;
        call(on?effStartProcess:effStopProcess);
        processing_=on;
    }
    void close() {
        if(!active_)return;
        processEnabled(false);
        if(mainsOn_)call(effMainsChanged);
        call(effClose);
        active_=false;
    }
    bool enableSerumMpe(std::span<const std::uint8_t> state,unsigned range) {
        auto configured=serumMpeState(state,range);
        if(configured.empty())return false;
        call(effSetChunk,0,static_cast<intptr_t>(configured.size()),configured.data());
        return true;
    }
    bool serumUnmodulated() const {
        // Public Mod 1 amt ... Mod16 amt in the supported 1.301 build.
        // An active slot may already route velocity. Leave that patch alone.
        if(!effect_->getParameter || effect_->numParams<=210)return false;
        for(int index=180;index<=210;index+=2)
            if(effect_->getParameter(effect_,index)!=.5f)return false;
        return true;
    }
    void readPianoteqBendRange() {
        if(!pianoteqPitch_)return;
        // Read the native mapping in cents using silent wheel messages. The
        // analyzer does not change the user's MIDI mapping or strike a key.
        auto measure=[&](unsigned wheel){
            std::array<float,blockSize*2> silent{};
            queueWheel(0,wheel);
            for(int i=0;i<4;++i)render(silent.data(),blockSize);
            char display[64]{};
            call(effGetParamDisplay,2,0,display);
            auto begin=std::string_view(display).find_first_not_of(" +");
            double cents=0.;
            if(begin!=std::string_view::npos)
                std::from_chars(display+begin,display+std::strlen(display),cents);
            return cents;
        };
        const auto previous=time_.samplePos;
        measure(8192);
        const auto down=-measure(4096)/50.;
        const auto up=measure(12288)/50.;
        measure(8192);
        time_.samplePos=previous;
        if(down>=.5 && down<=24.1 && up>=.5 && up<=24.1){
            bendDown_=down;
            bendUp_=up;
        }
        stopProcessing();
    }
#ifdef _WIN32
    void applyEditorSizeRequest() {
        if(const auto dimensions=editorSizeRequest_.exchange(0,std::memory_order_acq_rel)){
            editorWidth_=int(dimensions>>16);
            editorHeight_=int(dimensions&0xffff);
            editor_.resizeClient(editorWidth_,editorHeight_);
        }
    }
#endif
public:
    LegacyInstrument(const std::filesystem::path &path,double rate,int index,const std::string &initial,
                     bool unbentKeys):module_(path),rate_(rate){
        unbentKeys_=unbentKeys;
        if(index!=0)throw std::runtime_error("VST2 module only exposes one plugin");
        auto entry=reinterpret_cast<MainProc>(module_.symbol("VSTPluginMain"));
        if(!entry)entry=reinterpret_cast<MainProc>(module_.symbol("main"));
        if(!entry)throw std::runtime_error("This module does not export a VST2 entry point (VSTPluginMain or main).");
        time_.sampleRate=rate_;time_.tempo=120;time_.timeSigNumerator=4;time_.timeSigDenominator=4;
        {
            struct Reset {LegacyInstrument *old;~Reset(){constructing()=old;}} reset{constructing()};
            constructing()=this;
            effect_=entry(&host);
        }
        if(!effect_ || effect_->magic!=kEffectMagic || !effect_->dispatcher)
            throw std::runtime_error("VST2 module did not return a valid effect");
        effect_->reservedForHost1=this;
#ifdef _WIN64
        if(creationOwner_)ownerEffect_.bind(this);
#endif
        call(effOpen);
        active_=true;
        try{
            inputs_=effect_->numInputs;outputs_=effect_->numOutputs;
            if(inputs_<0 || inputs_>maxPorts || outputs_<1 || outputs_>maxPorts ||
                effect_->numParams<0 || effect_->numParams>pluginParameterCapacity ||
                !(effect_->processReplacing || effect_->process))
                throw std::runtime_error("Unsupported VST2 audio or parameter layout");
            call(effSetSampleRate,0,0,nullptr,static_cast<float>(rate_));
            call(effSetBlockSize,0,blockSize);
            const auto version=call(effGetVendorVersion);
            // Private host-pitch copies must not rewrite Serum's chunk or
            // Pianoteq 6's global pitch parameter, even on first activation.
            pianoteqPitch_=!unbentKeys && effect_->uniqueID==0x50743671 && version==0x60700 &&
                           effect_->numParams>2 && effect_->setParameter;
            char mpe[]="MPE";
            serumMpe_=!unbentKeys && effect_->uniqueID==0x58667358 && version==1301 && call(effCanDo,0,0,mpe)>0;
            // Pianoteq 9.0.2 accepts independent MIDI wheels, but parameter 2
            // is Main.Volume. Never use the v6 global pitch parameter here.
            pianoteq9_=effect_->uniqueID==pianoteq9Id && version==0x9000200;
            // The Bend Range control moved one slot between these two builds.
            if(effect_->uniqueID==0x73796e6a && effect_->getParameter){
                if(version==0x10100 && effect_->numParams==27)magicalBuild_=MagicalBuild::V110;
                if(version==0x10000 && effect_->numParams==26)magicalBuild_=MagicalBuild::V100;
            }
            perChannelPitch_=pianoteqPitch_ || pianoteq9_ || magical8bit();
            if(pianoteqPitch_)pitchZone_.bendSemitones=24;
            std::optional<float> savedMasterVolume;
            if(serumMpe_){
                pitchZone_.bendSemitones=48;
                // Serum 1.301 reloads the whole patch on an active effSetChunk.
                // Apply the saved patch and MPE range together before activation.
                if(initial.empty() || !restoresStateBeforeActivation())
                    perChannelPitch_=enableSerumMpe(saveState(),pitchZone_.bendSemitones);
                else{
                    perChannelPitch_=true;
                    // MasterVol has a smoothed transition. The streamed path warms
                    // the DSP at its initial gain and applies the saved gain only
                    // after that silent block. Keep the same first audible sample.
                    const float initialGain=effect_->getParameter(effect_,0);
                    restorePluginState(*this,initial);
                    const float patchGain=effect_->getParameter(effect_,0);
                    if(patchGain!=initialGain && std::isfinite(initialGain) && std::isfinite(patchGain)){
                        savedMasterVolume=patchGain;
                        effect_->setParameter(effect_,0,initialGain);
                    }
                }
            }
            // Unknown instruments keep the original shared wheel. Only the
            // isolated pitch check may propose assigning one channel per note.
            optionalChannelPitch_=!perChannelPitch_ && !serumMpe_ && (effect_->flags&effFlagsIsSynth);
            if(!unbentKeys_){
                voices_.reserve(256);
                if(perChannelPitch_ || optionalChannelPitch_ || serumMpe_)
                    for(auto &node:memberNodes_)node=voices_.extract(voices_.emplace(0,Voice{}).first);
            }
            for(int p=0;p<maxPorts;++p){inputPointers_[p]=input_[p].data();outputPointers_[p]=output_[p].data();}
#ifdef _WIN32
            editor_.setIconModule(path);
            char name[256]{};call(effGetEffectName,0,0,name);name[255]=0;
            if(!editor_.setPluginTitle(std::string_view(name)))editor_.setPluginTitle(path.stem().wstring());
#endif
            // Some legacy plugins initialize their DSP in effMainsChanged or
            // the first audio block. Do this before the worker has a deadline.
#ifdef CW_WIN64_PLUGIN_CONTEXT
            if(pianoteqPitch_ && !PluginLocalContext::workerOwner){
                // With 6.7.0 the attack differs from the second instance on.
                // Only activation needs fresh runtime state, not render or GUI.
                transportSound_.emplace();
                PluginLocalContext activation;
                activation.run([&]{call(effMainsChanged,0,1);});
            }else
#endif
                call(effMainsChanged,0,1);
            mainsOn_=true;
            std::array<float,blockSize*2> warmup{};
            render(warmup.data(),blockSize);
            stopProcessing();
            time_.samplePos=0.;
            if(savedMasterVolume){
                effect_->setParameter(effect_,0,*savedMasterVolume);
                if(effect_->getParameter(effect_,0)!=*savedMasterVolume)
                    throw std::runtime_error("Serum rejected the restored master volume");
            }
            // Pianoteq 6.7's first CC120 changes the following attack even
            // without active voices. Match loadState and transport reset before
            // measuring, using the same silent buffers as the bend-range probe.
            if(pianoteqPitch_)silence();
            readPianoteqBendRange();
            if(!unbentKeys_)readMagicalBendRange();
            // The processor and its warm-up have settled. Publish the fixed
            // contiguous edit table before any native editor can open.
            if(effect_->numParams>pluginParameterCapacity)throw std::runtime_error("Unsupported VST2 parameter count");
            if(effect_->numParams && effect_->getParameter && effect_->setParameter){
                parameterEdits_=std::make_unique<ParameterEdit[]>(effect_->numParams);
                editCount_.store(effect_->numParams,std::memory_order_release);
            }
#ifdef _WIN32
            // Magical 8bit Plug 2 clears sounding voices on effEditOpen.
            // Attach once, hidden, before this playback worker receives notes.
            if(magical8bit() && pluginEditorWindowOwner())openEditor(false);
#endif
        }catch(...){closeEditor();close();throw;}
    }
    bool restoresStateBeforeActivation() const {
        return serumMpe_ && effect_->numParams>0 && effect_->getParameter && effect_->setParameter;
    }
    ~LegacyInstrument() override {closeEditor();close();}
    bool canShareTransport() const noexcept {
        // Both devices are stopped. The graph owner can inspect these host
        // fields without waiting for the SDK thread to pump its window queue.
        // A wrapped receiver must keep its original control loop across loans.
        bool sameOwner=std::this_thread::get_id()==ownerThread_;
#ifdef _WIN64
        if(const auto *owner=directPluginOwner(*this))sameOwner=owner==creationOwner_;
#endif
        return sameOwner && active_ && mainsOn_ && !offline_ && !processing_ &&
            !unbentKeys_ && !logicalVoices();
    }
    const char *pitchSupport() const override {
        if(pitchAdjustment_.mts)return "MIDI Tuning Standard (single-note tuning)";
        return perChannelPitch_?"VST2 pitch bend per MIDI channel"
                               :"VST2 shared MIDI pitch bend (±2 semitones)";
    }
    std::uint32_t latencyFrames() const override{return std::uint32_t(std::max(0,effect_->initialDelay));}
    std::size_t inputBusCount() const override{return (inputs_+1)/2;}
    std::size_t outputBusCount() const override{return (outputs_+1)/2;}
    std::vector<PluginInputBus> inputBusInfo() const override {
        std::vector<PluginInputBus> buses;
        for(unsigned i=0;i<inputBusCount();++i)buses.push_back({i,i?"Input "+std::to_string(i+1):"Main input",std::uint32_t(std::min(2,inputs_-int(i)*2)),i==0,true});
        return buses;
    }
    std::vector<PluginOutputBus> outputBusInfo() const override {
        std::vector<PluginOutputBus> buses;
        for(unsigned i=0;i<outputBusCount();++i)buses.push_back({i,i?"Output "+std::to_string(i+1):"Main",std::uint32_t(std::min(2,outputs_-int(i)*2)),i==0,true});
        return buses;
    }
    bool setAudioInputBus(std::size_t bus,const float *audio) override{
        if(bus>=inputBusCount())return false;source_[bus]=audio;return true;
    }
    void setAudioInput(const float *audio) override{if(inputs_)source_[0]=audio;}
    double normalizedParameter(int index) const {
        const auto value=effect_->getParameter(effect_,index);
        return std::isfinite(value)?std::clamp(double(value),0.,1.):0.;
    }
    std::vector<std::uint32_t> playbackParameterIds() override {
        std::lock_guard lock(sdk_);
        if(!effect_->getParameter || !effect_->setParameter)return {};
        // VST2 parameter indices are contiguous. getParameter can enter
        // the plugin's DSP/control synchronisation on every single read.
        std::vector<std::uint32_t> ids(effect_->numParams);
        for(std::uint32_t i=0;i<ids.size();++i)ids[i]=i;
        return ids;
    }
    // The same getParameter and sdk_ guard as processing-thread automation.
    // No dispatcher calls or editor metadata requests on this path.
    bool canReadProcessorValues() const noexcept {return !editorOpened_.load(std::memory_order_acquire);}
    std::vector<PlaybackParameterValue> playbackParameterValues() override{
        std::lock_guard lock(sdk_);
        std::vector<PlaybackParameterValue> values;
        if(!effect_->getParameter || !effect_->setParameter)return values;
        // Some instruments synthesize thousands of parameter titles on demand.
        // Keep their indices and freshly read values without effGetParamName.
        values.reserve(effect_->numParams);
        for(unsigned i=0;i<effect_->numParams;++i)values.push_back({i,normalizedParameter(int(i)),false});
        return values;
    }
    std::string parameterName(std::uint32_t id) {
        char name[256]{};call(effGetParamName,int(id),0,name);name[255]=0;
        std::string text(name);
        if(text.empty() || std::ranges::any_of(text,[](unsigned char c){return c<32 || c>=127;}))text="Parameter "+std::to_string(id+1);
        // Pianoteq 9.0.2 mirrors the last MIDI member wheels. Restoring a
        // receipt overrides the first note's bend. The master stays writable.
        if(pianoteq9_ && id<editCount_.load(std::memory_order_acquire)){
            const bool memberWheel=text.starts_with("Root Unit.MIDI CC ") && text.ends_with("|129") &&
                                   text!="Root Unit.MIDI CC 0|129";
            parameterEdits_[id].role.store(memberWheel?ParameterRole::MemberWheel:ParameterRole::Control,std::memory_order_release);
        }
        return text;
    }
    bool needsParameterRole(std::uint32_t id) const noexcept {
        return pianoteq9_ && id<editCount_.load(std::memory_order_acquire) &&
               parameterEdits_[id].role.load(std::memory_order_acquire)==ParameterRole::Unknown;
    }
    void prepareAutomationParameter(std::uint32_t id) override {
        // Full snapshots and worker metadata already resolved these IDs.
        // Only a cold direct instance needs a query for the bound parameter.
        if(!needsParameterRole(id))return;
        const auto resolve=[&]{
            std::lock_guard lock(sdk_);
            if(parameterEdits_[id].role.load(std::memory_order_acquire)==ParameterRole::Unknown)parameterName(id);
        };
#ifdef _WIN64
        if(creationOwner_)return creationOwner_->invoke(resolve);
#endif
        resolve();
    }
    std::vector<PluginParameter> parameters() override{
        std::lock_guard lock(sdk_);
        std::vector<PluginParameter> result;
        if(!effect_->getParameter || !effect_->setParameter)return result;
        result.reserve(effect_->numParams);
        for(unsigned i=0;i<effect_->numParams;++i){
            auto text=parameterName(i);
            result.push_back({i,std::move(text),normalizedParameter(int(i)),false,false,isAutomationMirror(i)});
        }
        return result;
    }
    std::vector<PluginParameter> displayParameters(bool live,const KeepHiddenPluginParameter &) override {
        std::vector<PluginParameter> result;
        std::unique_lock lock(sdk_);
        if(!effect_->getParameter || !effect_->setParameter)return {};
        const auto count=unsigned(effect_->numParams);
        if(count>pluginParameterCapacity)return {};
        if(displayNamesDirty_.exchange(false,std::memory_order_acq_rel) || displayNames_.size()!=count)
            displayNames_.clear();
        result.reserve(count);
        displayNames_.reserve(count);
        for(unsigned i=0;i<count;++i){
            // A cold title scan can outlive the stopped frame that queued
            // it. A plain unlock/relock can repeatedly beat a waking DSP.
            if(i && !(i%32) && (live || processorWaiters_.load(std::memory_order_acquire))){
                lock.unlock();
                if(processorWaiters_.load(std::memory_order_acquire)){
                    // Yield only until acquisition, not through processing.
                    // Bound the courtesy if the waiter itself is suspended.
                    const auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(1);
                    do std::this_thread::yield();
                    while(processorWaiters_.load(std::memory_order_acquire) && std::chrono::steady_clock::now()<until);
                }
                lock.lock();
                if(count!=unsigned(effect_->numParams) || displayNames_.size()<i)return {};
            }
            if(i==displayNames_.size())displayNames_.push_back(parameterName(i));
            result.push_back({i,displayNames_[i],normalizedParameter(int(i)),false,false,isAutomationMirror(i)});
        }
        return result;
    }
    void setParameter(std::uint32_t id,double value) override {
        applyProjectParameter(id,value);
    }
    std::optional<double> applyProjectParameter(std::uint32_t id,double value) override {
        std::lock_guard lock(sdk_);
        return applyLockedParameter(id,value);
    }
    std::optional<double> applyLockedParameter(std::uint32_t id,double value) {
        if(id>=std::uint32_t(effect_->numParams) || !effect_->setParameter || !effect_->getParameter ||
           !std::isfinite(value) || isAutomationMirror(id))return {};
        const HostInput input(this);
        parameterPending_=true;
        effect_->setParameter(effect_,int(id),float(std::clamp(value,0.,1.)));
        const auto applied=effect_->getParameter(effect_,int(id));
        cacheBendRange(int(id),applied);
        if(!std::isfinite(applied))return {};
        return std::clamp(double(applied),0.,1.);
    }
    bool setAutomationParameter(std::uint32_t id,double value) override{
        if(!supportsParameterAutomation(id) || !std::isfinite(value))return false;
        auto lock=lockProcessor();
        if(latchedValue(id,curveGuard()))return true;
        const auto applied=applyLockedParameter(id,value);
        // A native editor on another thread can publish its first value
        // inside the setter. Repair that one collision without waiting for
        // the editor or replaying the value over subsequent manual changes.
        if(const auto edit=latchedValue(id,curveGuard());edit && (!applied || *applied!=*edit))
            applyLockedParameter(id,*edit);
        return true;
    }
    bool setManualAutomationParameter(std::uint32_t id,double value) override{
        if(!supportsParameterAutomation(id) || !std::isfinite(value))return false;
        // VST2 automated changes belong to the processing thread.
        auto lock=lockProcessor();
        applyLockedParameter(id,value);
        return true;
    }
    bool isAutomationMirror(std::uint32_t id) const noexcept override {
        return pianoteq9_ && id<editCount_.load(std::memory_order_acquire) &&
               parameterEdits_[id].role.load(std::memory_order_acquire)==ParameterRole::MemberWheel;
    }
    bool supportsParameterAutomation(std::uint32_t id) const override{return id<effect_->numParams && effect_->setParameter;}
    void publishUiEventClock(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t stamp) override {
        eventClock_.publish(frame,frames,rate,stamp);
    }
    std::int64_t uiEventFrameAt(std::uint64_t stamp) const override {return eventClock_.frameAt(stamp);}
    void setEditorReadGuard(std::uint32_t guard) noexcept override {editorGuard_.store(guard,std::memory_order_release);}
    void bindEditorReadGuard(std::uint32_t *token) noexcept override {sharedEditorGuard_.store(token,std::memory_order_release);}
    bool parameterGestureActive(std::uint32_t id) const override {
        return id<editCount_.load(std::memory_order_acquire) && parameterEdits_[id].touching.load(std::memory_order_acquire) &&
               !isAutomationMirror(id);
    }
    bool parameterLatched(std::uint32_t id,std::uint32_t guard) const override {
        return latchedValue(id,guard).has_value();
    }
    bool takeStateDirty() override{return dirty_.exchange(false,std::memory_order_acq_rel);}
    bool popPluginEdit(PluginEditEvent &event) override{
        for(;;){
            if(unclassifiedEdit_)event=*unclassifiedEdit_;
            else if(!edits_.pop(event))return false;
            // A cold editor can report a parameter before the panel opens.
            // Keep the queue in order without waiting for a modal SDK window.
            if(needsParameterRole(event.parameter)){
                if(!unclassifiedEdit_){
                    unclassifiedEdit_=event;
                    pendingRole_.store(event.parameter,std::memory_order_release);
                }
                return false;
            }
            unclassifiedEdit_.reset();
            if(!isAutomationMirror(event.parameter))return true;
        }
    }
    bool takePluginEditOverflow() override{return edits_.takeOverflow();}
    std::vector<std::uint8_t> saveState() override{
        std::lock_guard lock(sdk_);
        if((effect_->flags & effFlagsProgramChunks)==0)return {};
        void *block=nullptr;const auto size=call(effGetChunk,0,0,&block);
        if(size<0 || std::size_t(size)>maxChunk)throw std::runtime_error("Invalid VST2 plugin state size");
        if(!block || !size)return {};
        const auto *data=static_cast<const std::uint8_t *>(block);
        return {data,data+size};
    }
    void loadState(const std::vector<std::uint8_t> &state) override{
        if(pitchAdjustment_.clapMidi2 || (pitchAdjustment_.mts && perChannelPitch_ && !optionalChannelPitch_))
            throw std::runtime_error("Incompatible VST2 tuning route");
        if(state.empty()){
            // Parameter-only snapshots still need the default patch's MPE setup.
            if(serumMpe_ && !mainsOn_)perChannelPitch_=enableSerumMpe(saveState(),pitchZone_.bendSemitones);
            return;
        }
        std::lock_guard lock(sdk_);
        if(state.size()>maxChunk || !(effect_->flags & effFlagsProgramChunks))throw std::runtime_error("Invalid VST2 state");
        displayNamesDirty_.store(true,std::memory_order_release);
        if(!serumMpe_ || !enableSerumMpe(state,pitchZone_.bendSemitones)){
            auto chunk=state;call(effSetChunk,0,static_cast<intptr_t>(chunk.size()),chunk.data());
            if(serumMpe_)perChannelPitch_=false;
        }else{
            perChannelPitch_=true;
        }
        silence();
        if(pianoteqPitch_)readPianoteqBendRange();
        readMagicalBendRange();
    }
    void setOfflineRender(bool offline) override{offline_=offline;}
    void setTransport(double bpm,double beat,int numerator,int denominator,bool playing,bool looping,double start,double end) override{
        time_.tempo=bpm;time_.ppqPos=beat;time_.timeSigNumerator=numerator;time_.timeSigDenominator=denominator;
        time_.cycleStartPos=start;time_.cycleEndPos=end;
        time_.flags=static_cast<VstTimeInfoFlags>(kVstPpqPosValid|kVstTempoValid|kVstTimeSigValid|
            (playing?kVstTransportPlaying:0)|(looping?kVstTransportCycleActive|kVstCyclePosValid:0));
    }
    void setTransportSamplePosition(std::optional<std::int64_t> frame) override {if(frame)time_.samplePos=double(*frame);}
    bool configureProjectMidiSource(unsigned channel,bool) override {
        if(channel>15)return false;
        channel_=channel;
        scopedMidi_=true;
        return true;
    }
    std::uint32_t midiNoteChannelMask() const override{return perChannelPitch_?0:0xffff;}
    bool supportsLivePitch() const override{return true;}
    bool usesSharedMidiPitchBend() const override{return !pitchAdjustment_.mts && !perChannelPitch_;}
    bool supportsMpeMasterPitch() const override{return perChannelPitch_;}
    bool reservesMpeDamperMembers() const override{return perChannelPitch_;}
    bool reservesMpeSostenutoMembers() const override{return perChannelPitch_;}
    std::optional<MpeOutputConfig> mpeOutputConfiguration() const override {
        if(perChannelPitch_)return pitchZone_;
        return optionalChannelPitch_?std::optional(MpeOutputConfig{}):std::nullopt;
    }
    bool configureMpeOutput(MpeOutputConfig config) override {
        if(pitchAdjustment_.mts && config.useMidiMpe)return false;
        if(optionalChannelPitch_){
            // This is channel allocation only. Do not send a zone setup or
            // assume a plugin responds to RPN. Measure its actual wheel gain.
            if(config!=MpeOutputConfig{} && (config!=MpeOutputConfig{false,15,2,true} ||
               pitchAdjustment_.originalMpe!=MpeOutputConfig{}))return false;
            if(config.useMidiMpe!=perChannelPitch_){
                silence();
                perChannelPitch_=config.useMidiMpe;
                if(perChannelPitch_)pitchZone_=config;
            }
            return true;
        }
        if(!perChannelPitch_ || !config.valid() || (serumMpe_ && config.upper))return false;
        if(serumMpe_ && config.bendSemitones!=pitchZone_.bendSemitones &&
           !enableSerumMpe(saveState(),config.bendSemitones))return false;
        if(!serumMpe_)config.bendSemitones=pitchZone_.bendSemitones;
        config.useMidiMpe=true;
        if(config!=pitchZone_){silence();pitchZone_=config;}
        return true;
    }
    bool setMpeMasterPitch(double cents) override {
        if(!perChannelPitch_ || !validMpeMasterPitch(cents,false) || availableEvents()<voices_.size())return false;
        masterCents_=cents;
        if(!pianoteqPitch_)for(auto &[id,voice]:voices_)retuneMember(voice);
        return true;
    }
    bool noteOn(std::uint64_t id,double hz,double velocity) override{return noteOnMidiChannel(id,hz,velocity,channel_);}
    bool noteOnMidiChannel(std::uint64_t id,double hz,double velocity,unsigned channel) override{
        if(!id || voices_.contains(id) || channel>=16 || !(hz>0 && hz<rate_/2.) ||
           !(velocity>0 && velocity<=1) || availableEvents()<2)return false;
        auto pitch=midiPitch(hz);
        if(unbentKeys_){
            const auto key=std::round(pitch);
            if(privateId_ || !(key>=0 && key<=127) ||
               !queue(0x90|channel,unsigned(key),unsigned(std::max(1l,std::lround(velocity*127)))))return false;
            privateId_=id;privateChannel_=channel;privateKey_=unsigned(key);
            return true;
        }
        if(pitchAdjustment_.mts){
            if(perChannelPitch_ || !mts::pitchValue(pitch))return false;
            std::array<bool,128> used{};
            for(const auto &entry:voices_)used[entry.second.key]=true;
            const int key=mts::availableKey(std::min(int(std::round(pitch)),127),used);
            if(key<0 || !tuneKey(key,pitch+pitchAdjustment_.keyOffset(key)))return false;
            queue(0x90|channel,unsigned(key),unsigned(std::max(1l,std::lround(velocity*127))));
            voices_.emplace(id,Voice{channel,unsigned(key),pitch,8192});
        }else if(perChannelPitch_){
            const auto key=pitchZone_.keyForPitch(pitch);
            if(!key)return false;
            const auto member=pitchMembers_.acquire(pitchZone_,activeMembers()|pedalMembers_.reserved);
            if(!member)return false;
            pitch+=pitchAdjustment_.keyOffset(*key);
            const double request=pitch+masterCents_/100.-*key;
            const auto wheel=channelWheel(pitchAdjustment_.offset(request));
            // Magical 8bit 1.0.0 discards bends sent before Note On.
            const bool bendAfterNote=magicalBuild_==MagicalBuild::V100 || pitchAdjustment_.reverseBendOrder;
            if(!bendAfterNote)queueWheel(*member,wheel);
            queue(0x90|*member,unsigned(*key),unsigned(std::max(1l,std::lround(velocity*127))));
            if(bendAfterNote)queueWheel(*member,wheel);
            addMember(id,Voice{*member,unsigned(*key),pitch,wheel,MpeBendMotion::attack(request,wheel)});
            if(serumMpe_)serumVelocity_.noteOn(*member,velocity);
        }else{
            const auto note=sharedPitch_.note(channel,pitch,velocity);
            if(!note)return false;
            if(sharedPitch_.needsBend(channel,note->bend))queueWheel(channel,unsigned(note->bend));
            queue(0x90|channel,unsigned(note->key),unsigned(std::max(1l,std::lround(velocity*127))));
            sharedPitch_.noteOn(channel,*note);
            voices_.emplace(id,Voice{channel,unsigned(note->key),pitch,unsigned(note->bend)});
        }
        if(transportSound_)transportSound_->play();
        if(serumMpe_){
            serumHasNoteHistory_=true;
            discardSerumRelease_=false;
        }
        return true;
    }
    bool isNoteHeld(std::uint64_t id) const override{return unbentKeys_ ? (id && id==privateId_) : voices_.contains(id);}
    void setPitch(std::uint64_t id,double hz) override {
        if(!(hz>0 && hz<rate_/2.))return;
        const auto it=voices_.find(id);
        if(it==voices_.end())return;
        auto &voice=it->second;
        const auto pitch=midiPitch(hz)+(perChannelPitch_ || pitchAdjustment_.mts ? pitchAdjustment_.keyOffset(voice.key) : 0.);
        if(pitchAdjustment_.mts && !tuneKey(voice.key,pitch))return;
        voice.pitch=pitch;
        if(pitchAdjustment_.mts || pianoteqPitch_)return;
        if(perChannelPitch_)retuneMember(voice);
        else if(const auto wheel=sharedPitch_.retune(voice.channel,voice.key,voice.pitch);
                wheel && sharedPitch_.needsBend(voice.channel,*wheel) && queueWheel(voice.channel,unsigned(*wheel)))
            sharedPitch_.setBend(voice.channel,*wheel);
    }
    void noteOff(std::uint64_t id) override{
        if(unbentKeys_){
            if(id && privateId_==id && queue(0x80|privateChannel_,privateKey_))privateId_=0;
            return;
        }
        if(const auto it=voices_.find(id);it!=voices_.end() && queue(0x80|it->second.channel,it->second.key)){
            if(perChannelPitch_){
                pedalMembers_.release(it->second.channel);
                removeMember(it);
            }else{
                if(!pitchAdjustment_.mts)sharedPitch_.noteOff(it->second.channel,it->second.key);
                voices_.erase(it);
            }
        }
    }
    void releaseAllNotes(std::uint64_t through) override{
        if(privateId_ && privateId_<=through)noteOff(privateId_);
        for(auto it=voices_.begin();it!=voices_.end();)if(it->first<=through){
            const auto id=it->first;++it;noteOff(id);
        }else ++it;
    }
    void silence() override{
        if(unbentKeys_){
            // Keep the queued Note Off when a just-released voice is stolen.
            events_.numEvents=0;
            queue(0xb0|privateChannel_,64);
            queue(0x80|privateChannel_,privateKey_);
            queue(0xb0|privateChannel_,120);
            queue(0xb0|privateChannel_,123);
            privateId_=0;
            return;
        }
        events_.numEvents=0;
        // Legacy instruments may ignore All Notes Off. Release tracked keys
        // on their original channels, including individually allocated MPE voices.
        unsigned active=activeMembers()|pedalMembers_.reserved;
        for(unsigned channel=0;channel<16;++channel)
            if(active&(1u<<channel))queue(0xb0|channel,64);
        for(const auto &[id,voice]:voices_){
            if(availableEvents()<=48)break; // Reserve the channel-wide panic and bend reset.
            queue(0x80|voice.channel,voice.key);
        }
        // Loading a Serum patch can already have changed perChannelPitch_.
        while(membersInUse_)removeMember(voices_.begin());
        voices_.clear();
        sharedPitch_.reset();pedalMembers_={};controllerSelector_={};masterCents_=0.;
        pianoteqWideBend_.reset();pianoteqWideChannels_=0;pitchMembers_={};serumVelocity_={};
        // Pianoteq 9.0.2 latches the centred wheel after CC120 even when
        // a different bend precedes Note On in the same block. Each member
        // already receives its explicit wheel (including unison) at Note On.
        const bool resetWheel=!(perChannelPitch_ && effect_->uniqueID==pianoteq9Id);
        for(unsigned c=0;c<16;++c){
            queue(0xb0|c,120);
            queue(0xb0|c,123);
            if(resetWheel)queueWheel(c,8192);
        }
    }
    StoppedRelease stoppedRelease() const noexcept {
        if(perChannelPitch_ && effect_->uniqueID==pianoteq9Id)return StoppedRelease::ResetAndDiscard;
        return pianoteqPitch_?StoppedRelease::Discard:StoppedRelease::Native;
    }
    void discardStoppedAudio() noexcept {
        if(transportSound_)transportSound_->stopIfPlaying();
    }
    void silenceAfterTransportStop(){
        if(std::exchange(serumHasNoteHistory_,false)){
            discardSerumRelease_=true;
            serumQuietFrames_=0;
        }
        silence();
    }
    std::size_t logicalVoices() const override{return privateId_ ? 1 : voices_.size();}
    bool sendMidiCCBatch(std::span<const MidiCCMessage> messages) override{
        if(std::ranges::any_of(messages,[](const auto &m){return !m.validForPlayback();}))return false;
        if(perChannelPitch_)return sendChannelPitchCC(messages);
        if(messages.size()>availableEvents()/2)return false;
        for(const auto &m:messages){
            queue(0xb0|m.channel,m.controller,m.value);
            sharedPitch_.control(m.channel,m.controller,m.value);
            if(m.controller==120 || m.controller>=123)
                std::erase_if(voices_,[&](const auto &entry){return entry.second.channel==m.channel;});
            if(m.controller==121)if(const auto wheel=sharedPitch_.bendAfterControllerReset()){
                queueWheel(m.channel,unsigned(*wheel));sharedPitch_.setBend(m.channel,*wheel);
            }
        }
        return true;
    }
    bool sendMidiCC(MidiCCMessage message) override{return sendMidiCCBatch({&message,1});}
    MidiCCCapabilities midiCCCapabilities() const override{
        MidiCCCapabilities result;for(auto &channel:result.channels)channel.fill(UINT64_MAX);return result;
    }
    MidiProgramCapabilities midiProgramCapabilities() const override{
        MidiProgramCapabilities result;
        result.counts.fill(std::uint16_t(std::clamp(effect_->numPrograms,0,128)));
        return result;
    }
    bool sendMidiProgramBatch(std::span<const MidiProgramMessage> messages) override{
        if(messages.size()>midi_.size()-events_.numEvents)return false;
        const auto capabilities=midiProgramCapabilities();
        if(std::ranges::any_of(messages,[&](const auto &m){return !capabilities.supports(m.channel,m.program);}))return false;
        for(const auto &m:messages)queue(0xc0|m.channel,m.program);
        if(!messages.empty())programQueued_=true;
        return true;
    }
    void stopProcessing() override {std::lock_guard lock(sdk_);processEnabled(false);lastFrames_=0;}
    void render(float *stereo,int frames) override{
        auto lock=lockProcessor();
        if(frames<0 || frames>blockSize)throw std::runtime_error("Invalid VST2 processing block");
        processEnabled(true);
        for(int p=0;p<inputs_;++p){
            const auto *audio=source_[p/2];
            for(int i=0;i<frames;++i)input_[p][i]=audio?audio[i*2+p%2]:0;
        }
        for(int p=0;p<outputs_;++p)std::fill_n(output_[p].data(),frames,0.f);
        if(pianoteqPitch_)renderPianoteqBends();
        if(serumMpe_ && perChannelPitch_ && events_.numEvents)
            serumVelocity_.update(activeMembers()|pedalMembers_.reserved,
                                  serumVelocity_.hasAttack() && serumUnmodulated());
        const HostInput input(this,std::exchange(parameterPending_,false) || events_.numEvents);
        if(events_.numEvents)call(effProcessEvents,0,0,&events_);
        auto process=effect_->processReplacing?effect_->processReplacing:effect_->process;
        process(effect_,inputPointers_.data(),outputPointers_.data(),frames);
        if(std::exchange(programQueued_,false))displayNamesDirty_.store(true,std::memory_order_release);
        if(serumMpe_ && perChannelPitch_)serumVelocity_.apply(outputPointers_.data(),outputs_,frames);
        if(transportSound_ && transportSound_->stopped())
            for(int port=0;port<outputs_;++port)std::fill_n(output_[port].data(),frames,0.f);
        if(discardSerumRelease_){
            // Serum 1.301 responds to Note Off but still renders the old
            // release after All Sound Off. Let its envelopes advance while
            // suppressing that release until silence or a fresh Note On.
            bool silent=true;
            for(int port=0;port<outputs_;++port){
                silent &= std::all_of(output_[port].data(),output_[port].data()+frames,
                    [](float sample){return std::abs(sample)<=1e-6f;});
                std::fill_n(output_[port].data(),frames,0.f);
            }
            serumQuietFrames_=silent?serumQuietFrames_+frames:0;
            discardSerumRelease_=serumQuietFrames_<blockSize;
        }
        events_.numEvents=0;source_.fill(nullptr);
        for(int p=0;p<outputs_;p+=2)
            for(int i=0;i<frames;++i){
                rendered_[p/2][i*2]=output_[p][i];
                rendered_[p/2][i*2+1]=output_[std::min(p+1,outputs_-1)][i];
            }
        lastFrames_=frames;std::copy_n(rendered_[0].data(),frames*2,stereo);
        time_.samplePos+=frames;
    }
    bool copyOutputBus(std::size_t bus,float *output,int frames) const override{
        if(bus>=outputBusCount() || frames<0 || frames>lastFrames_)return false;
        std::copy_n(rendered_[bus].data(),frames*2,output);return true;
    }
#ifdef _WIN32
    bool editorVisible() const noexcept override{return editor_.visible();}
#endif
    bool showEditor() override{return openEditor(true);}
    bool openEditor([[maybe_unused]] bool visible){
#ifdef _WIN32
        // GUI opcodes run on the owner thread. Holding the DSP lock across
        // effEditOpen can stall the isolated worker while a window is painted.
        if(offline_ || !(effect_->flags & effFlagsHasEditor) || (visible && pluginEditorModalBlocked()))return false;
        if(editorOpened_)return !visible || editor_.show();
        ERect *bounds=nullptr;
        call(effEditGetRect,0,0,&bounds);
        if(bounds && bounds->Width()>0 && bounds->Height()>0){editorWidth_=bounds->Width();editorHeight_=bounds->Height();}
        editor_.context=this;
        if(transportSound_)editor_.instrumentSound=&*transportSound_;
        editor_.closed=[](void *context){static_cast<LegacyInstrument *>(context)->hideEditor();};
        const auto parent=editor_.create(editorWidth_,editorHeight_,false);
        if(!parent)return false;
        editor_.setUserResizable(false);
        call(effEditOpen,0,0,parent);
        editorOpened_=true;
        bounds=nullptr;call(effEditGetRect,0,0,&bounds);
        if(bounds && bounds->Width()>0 && bounds->Height()>0){
            editorWidth_=bounds->Width();editorHeight_=bounds->Height();
            editor_.resizeClient(editorWidth_,editorHeight_);
        }
        applyEditorSizeRequest();
        if((bounds || GetWindow(parent,GW_CHILD)) && (!visible || editor_.show()))return true;
        closeEditor();
        return false;
#else
        return false;
#endif
    }
    void hideEditor() override{
#ifdef _WIN32
        // Reopening the retained child must not silence a sustained key.
        if(magical8bit()){editor_.hide();return;}
#endif
        closeEditor();
    }
    void closeEditor(){
#ifdef _WIN32
        if(editorOpened_){editorOpened_=false;call(effEditClose);}
        editor_.hide();
#endif
    }
    void setEditorAppearance(const PluginEditorAppearance &appearance) noexcept override {
#ifdef _WIN32
        editor_.setAppearance(appearance);
#else
        (void)appearance;
#endif
    }
    PluginPresetAction takePresetMenuRequest() noexcept override {
#ifdef _WIN32
        return editor_.takePresetMenuRequest();
#else
        return PluginPresetAction::None;
#endif
    }
    bool needsEditorIdle()const noexcept{
        return editorOpened_.load(std::memory_order_acquire) || pendingRole_.load(std::memory_order_acquire)!=UINT32_MAX;
    }
    void resolvePendingRole(){
        auto id=pendingRole_.load(std::memory_order_acquire);
        if(id==UINT32_MAX)return;
        if(needsParameterRole(id)){
            std::unique_lock lock(sdk_,std::try_to_lock);
            if(!lock)return;
            if(needsParameterRole(id))parameterName(id);
        }
        // Once the role is published, the consumer can request the next ID.
        pendingRole_.compare_exchange_strong(id,UINT32_MAX,std::memory_order_acq_rel);
    }
    void mainThreadTick() override{
        resolvePendingRole();
#ifdef _WIN32
        if(editorOpened_ && (!magical8bit() || editor_.hasVisibleEmbeddedChild())){
            applyEditorSizeRequest();
            call(effEditIdle);
        }
#endif
    }
};
}
bool canShareDirectVst2Transport(const IInstrument &source) noexcept {
    const auto *legacy=dynamic_cast<const LegacyInstrument *>(&source);
    return legacy && legacy->canShareTransport();
}
void discardStoppedVst2Audio(IInstrument &source) noexcept {
    if(auto *vst2=dynamic_cast<LegacyInstrument *>(&source))vst2->discardStoppedAudio();
}
StoppedRelease vst2StoppedRelease(const IInstrument &source) noexcept {
    if(const auto *vst2=dynamic_cast<const LegacyInstrument *>(&source))return vst2->stoppedRelease();
    return StoppedRelease::Native;
}
void silencePluginAfterTransportStop(IInstrument &plugin){
    if(auto *vst2=dynamic_cast<LegacyInstrument *>(&plugin))vst2->silenceAfterTransportStop();
    else plugin.silence();
}
std::unique_ptr<IInstrument> makeVst2FromState(const std::filesystem::path &path,double rate,int index,const std::string &state,bool unbentKeys){
    auto plugin=makeNativeReceiver<LegacyInstrument>(path,rate,index,state,unbentKeys);
    if(!state.empty() && !plugin->restoresStateBeforeActivation())restorePluginState(*plugin,state);
    return plugin;
}
std::unique_ptr<IInstrument> makeVst2(const std::filesystem::path &path,double rate,int index){
    return makeVst2FromState(path,rate,index,{});
}
}
