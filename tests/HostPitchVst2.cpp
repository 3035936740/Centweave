// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Diagnostic oscillator for both the 32-bit bridge and native legacy host.
// Deliberately ignores pitch wheel messages. No editor or external resources.
#include "VstDefinitions.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <future>
#include <numbers>
#include <utility>

namespace {
using namespace Vst;
struct Probe {
    AEffect abi{};
    inline static std::atomic<Probe *> current{nullptr};
    inline static thread_local bool reenter=false;
    Probe *sibling=nullptr;
    intptr_t entryRate=0;
    inline static std::atomic<unsigned> titles{0},wheelWrites{0};
    const bool wheelLayout=std::getenv("CENTWEAVE_TEST_VST2_WHEELS")!=nullptr;
    std::array<float,3> wheels{.5f,.5f,.5f};
    AudioMasterCallbackFunc host;
    bool echo=false,processEcho=false;
    float nextEditorValue=-1;
    bool editDuringSet=false;
    std::future<void> editor;
    void echoInput(){
        if(!echo)return;
        host(&abi,audioMasterBeginEdit,0,0,nullptr,0);
        host(&abi,audioMasterAutomate,0,0,nullptr,gain);
        host(&abi,audioMasterEndEdit,0,0,nullptr,0);
        processEcho=true;
    }
    struct Voice {double phase=0,step=0,gain=0;};
    std::array<Voice,128> keys{};
    double rate=48000;
    float gain=.625f;
    const bool patchLayout=std::getenv("CENTWEAVE_TEST_VST2_PATCH")!=nullptr;
    unsigned char patch=0;
    static Probe &self(AEffect *effect){return *static_cast<Probe *>(effect->object);}
    static intptr_t VSTCALLBACK dispatch(AEffect *e,VstOpcodeToPlugin op,int32 index,intptr_t size,void *data,float value){
        auto &s=self(e);
        switch(op){
        case effOpen:
            if(auto *other=std::exchange(s.sibling,nullptr)){
                if(s.host(nullptr,audioMasterGetTime,0,0,nullptr,0) ||
                   s.host(e,audioMasterGetSampleRate,0,0,nullptr,0)!=s.entryRate)return 0;
                other->host(&other->abi,audioMasterAutomate,0,0,nullptr,.75f);
            }
            return 0;
        case effClose:delete &s;return 1;
        case effGetVstVersion:return kVstVersion;
        case effGetEffectName:std::strcpy(static_cast<char *>(data),"Host pitch test");return 1;
        case effGetVendorVersion:return s.wheelLayout?0x9000200:0;
        case effGetParamName:{
            constexpr const char *names[]{"Gain","Root Unit.MIDI CC 0|129","Root Unit.MIDI CC 1|129","Root Unit.MIDI CC 13|129"};
            ++titles;
            if(index<0 || index>=e->numParams)return 0;
            std::strcpy(static_cast<char *>(data),names[index]);return 1;
        }
        case effGetChunk:
            if(!s.patchLayout || !data)return 0;
            *static_cast<void **>(data)=&s.patch;
            return 1;
        case effSetChunk:
            if(!s.patchLayout || !data || size!=1)return 0;
            s.patch=*static_cast<const unsigned char *>(data);
            return 1;
        case effSetSampleRate:s.rate=value;return 1;
        case effProcessEvents:
            s.echoInput();
            for(const auto *event:*static_cast<const VstEvents *>(data)){
                if(!event || event->type!=kVstMidiType)continue;
                const auto &bytes=static_cast<const VstMidiEvent *>(event)->midiData;
                const int command=int(bytes[0])&0xf0,key=int(bytes[1])&127,v=int(bytes[2])&127;
                if(command==0x90 && v){
                    s.keys[key]={0,2*std::numbers::pi*440*std::exp2((key-69)/12.)/s.rate,.1*v/127.};
                }else if(command==0x80 || command==0x90)s.keys[key]={};
                else if(command==0xb0 && (key==120 || key==123))s.keys={};
            }
            return 1;
        default:return 0;
        }
    }
    static void VSTCALLBACK render(AEffect *e,float **,float **out,int32 frames){
        auto &s=self(e);
        if(s.processEcho){
            s.processEcho=false;
            s.host(e,audioMasterAutomate,0,0,nullptr,s.gain);
        }
        for(int i=0;i<frames;++i){
            double x=0;
            for(auto &key:s.keys)if(key.gain){
                x+=key.gain*std::sin(key.phase);
                key.phase+=key.step;
            }
            out[0][i]=out[1][i]=float(x*(s.patch?-s.gain:s.gain));
        }
    }
    explicit Probe(AudioMasterCallbackFunc callback):host(callback){
        abi.magic=kEffectMagic;abi.object=this;abi.uniqueID=wheelLayout?0x50743971:0x43575074;
        abi.dispatcher=dispatch;abi.processReplacing=render;
        abi.numPrograms=1;abi.numParams=wheelLayout?4:1;abi.numOutputs=2;
        abi.flags=VstFlags(effFlagsCanReplacing | effFlagsIsSynth | (patchLayout?effFlagsProgramChunks:0));
        abi.getParameter=[](AEffect *e,int32 id){return id?self(e).wheels.at(id-1):self(e).gain;};
        abi.setParameter=[](AEffect *e,int32 id,float v){
            auto &s=self(e);
            if(id){if(id>1)++wheelWrites;s.wheels.at(id-1)=v;return;}
            // Simulate an editor switching polarity without changing a public
            // parameter or sending any callbacks. Only the primary sees this
            // command. The host forwards its unchanged gain to private voices.
            if(s.patchLayout && v==.8125f && s.gain==.39f){s.patch=1;return;}
            if(s.nextEditorValue>=0){
                const auto value=std::exchange(s.nextEditorValue,-1.f);
                s.editor=std::async(std::launch::async,[e,value]{
                    self(e).host(e,audioMasterAutomate,0,0,nullptr,value);
                });
                // A callback that needs the host's SDK lock must fail this
                // test without deadlocking. Join only after the setter exits.
                s.editDuringSet=s.editor.wait_for(std::chrono::seconds(2))==std::future_status::ready;
            }
            s.gain=v;
            s.echoInput();
        };
        if(std::exchange(reenter,false) && (sibling=current.load())){
            // A stale yet valid host pointer catches early reads without
            // crashing a regressed host. Both entry queries belong to us.
            abi.reservedForHost1=sibling->abi.reservedForHost1;
            entryRate=host(&abi,audioMasterGetSampleRate,0,0,nullptr,0);
            if(entryRate!=host(nullptr,audioMasterGetSampleRate,0,0,nullptr,0))entryRate=0;
            abi.reservedForHost1=nullptr;
            sibling->host(&sibling->abi,audioMasterAutomate,0,0,nullptr,.25f);
        }
        current.store(this);
    }
    ~Probe(){auto *expected=this;current.compare_exchange_strong(expected,nullptr);}
};
}
#ifdef _WIN32
#define CW_TEST_EXPORT __declspec(dllexport)
#else
#define CW_TEST_EXPORT __attribute__((visibility("default")))
#endif
extern "C" CW_TEST_EXPORT Vst::AEffect *VSTCALLBACK VSTPluginMain(Vst::AudioMasterCallbackFunc host){
    return &(new Probe(host))->abi;
}
extern "C" CW_TEST_EXPORT intptr_t cw_test_vst2_reentry(bool arm){
    auto *probe=Probe::current.load();
    if(!probe)return 0;
    if(arm){Probe::reenter=true;return 1;}
    return probe->entryRate;
}
extern "C" CW_TEST_EXPORT unsigned cw_test_vst2_wheel_stats(bool writes){
    return writes?Probe::wheelWrites.load():Probe::titles.load();
}
// Only the single-instance automation test drives these callbacks. Leave the
// pitch and multi-instance worker fixtures free of synthetic edit traffic.
extern "C" CW_TEST_EXPORT intptr_t cw_test_vst2_edit(Vst::VstOpcodeToHost opcode,Vst::int32 index,float value){
    auto *probe=Probe::current.load();
    if(!probe)return -1;
    probe->echo=true;
    if(opcode==Vst::audioMasterAutomate && !index && value>=0 && value<=1)probe->gain=value;
    return probe->host(&probe->abi,opcode,index,0,nullptr,value);
}
extern "C" CW_TEST_EXPORT bool cw_test_vst2_edit_in_setter(float value){
    auto *probe=Probe::current.load();
    if(!probe)return false;
    if(value>=0){
        if(value>1 || probe->editor.valid())return false;
        probe->nextEditorValue=value;
        return true;
    }
    if(!probe->editor.valid())return false;
    probe->editor.get();
    return probe->editDuringSet;
}
