// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Diagnostic oscillator for both the 32-bit bridge and native legacy host.
// Deliberately ignores pitch wheel messages. No editor or external resources.
#include "VstDefinitions.h"
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>

namespace {
using namespace Vst;
struct Probe {
    AEffect abi{};
    struct Voice {double phase=0,step=0,gain=0;};
    std::array<Voice,128> keys{};
    double rate=48000;
    float gain=.625f;
    static Probe &self(AEffect *effect){return *static_cast<Probe *>(effect->object);}
    static intptr_t VSTCALLBACK dispatch(AEffect *e,VstOpcodeToPlugin op,int32,intptr_t,void *data,float value){
        auto &s=self(e);
        switch(op){
        case effClose:delete &s;return 1;
        case effGetVstVersion:return kVstVersion;
        case effGetEffectName:std::strcpy(static_cast<char *>(data),"Host pitch test");return 1;
        case effGetParamName:std::strcpy(static_cast<char *>(data),"Gain");return 1;
        case effSetSampleRate:s.rate=value;return 1;
        case effProcessEvents:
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
        for(int i=0;i<frames;++i){
            double x=0;
            for(auto &key:s.keys)if(key.gain){
                x+=key.gain*std::sin(key.phase);
                key.phase+=key.step;
            }
            out[0][i]=out[1][i]=float(x*s.gain);
        }
    }
    Probe(){
        abi.magic=kEffectMagic;abi.object=this;abi.uniqueID=0x43575074;
        abi.dispatcher=dispatch;abi.processReplacing=render;
        abi.numPrograms=1;abi.numParams=1;abi.numOutputs=2;
        abi.flags=VstFlags(effFlagsCanReplacing | effFlagsIsSynth);
        abi.getParameter=[](AEffect *e,int32){return self(e).gain;};
        abi.setParameter=[](AEffect *e,int32,float v){self(e).gain=v;};
    }
};
}
#ifdef _WIN32
#define CW_TEST_EXPORT __declspec(dllexport)
#else
#define CW_TEST_EXPORT __attribute__((visibility("default")))
#endif
extern "C" CW_TEST_EXPORT Vst::AEffect *VSTCALLBACK VSTPluginMain(Vst::AudioMasterCallbackFunc){
    return &(new Probe)->abi;
}
