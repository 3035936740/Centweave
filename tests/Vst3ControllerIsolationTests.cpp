// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <array>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <cmath>
using namespace Steinberg;using namespace Steinberg::Vst;
namespace {
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
class State final:public IBStream {
    std::size_t at_=0;uint32 refs_=1;
public:
    std::array<double,32> values{};
    tresult PLUGIN_API queryInterface(const TUID id,void **out) override {if(!out)return kInvalidArgument;*out=nullptr;if(std::memcmp(id,IBStream_iid,16) && std::memcmp(id,FUnknown_iid,16))return kNoInterface;*out=static_cast<IBStream *>(this);addRef();return kResultOk;}
    uint32 PLUGIN_API addRef() override{return ++refs_;}
    uint32 PLUGIN_API release() override{return --refs_;}
    tresult PLUGIN_API read(void *out,int32 bytes,int32 *done) override {if(bytes<0 || !out || at_+bytes>sizeof(values))return kResultFalse;std::memcpy(out,reinterpret_cast<const char *>(values.data())+at_,bytes);at_+=bytes;if(done)*done=bytes;return kResultOk;}
    tresult PLUGIN_API write(void *in,int32 bytes,int32 *done) override {if(bytes<0 || !in || at_+bytes>sizeof(values))return kResultFalse;std::memcpy(reinterpret_cast<char *>(values.data())+at_,in,bytes);at_+=bytes;if(done)*done=bytes;return kResultOk;}
    tresult PLUGIN_API seek(int64 offset,int32 mode,int64 *result) override {const auto next=offset+(mode==kIBSeekCur?int64(at_):mode==kIBSeekEnd?int64(sizeof(values)):0);if(next<0 || next>sizeof(values))return kResultFalse;at_=std::size_t(next);if(result)*result=next;return kResultOk;}
    tresult PLUGIN_API tell(int64 *position) override {if(!position)return kInvalidArgument;*position=int64(at_);return kResultOk;}
};
struct Instance {
    HMODULE module=nullptr;IPluginFactory *factory=nullptr;IComponent *component=nullptr;IEditController *controller=nullptr;IAudioProcessor *processor=nullptr;
    ~Instance(){if(processor){processor->setProcessing(false);if(component)component->setActive(false);processor->release();}if(controller)controller->release();if(component){component->terminate();component->release();}if(factory)factory->release();if(module)FreeLibrary(module);}
};
class ValueQueue final:public IParamValueQueue {
    uint32 refs_=1;ParamID id_;ParamValue value_;
public:
    ValueQueue(ParamID id,ParamValue value):id_(id),value_(value){}
    tresult PLUGIN_API queryInterface(const TUID id,void **out) override{if(!out)return kInvalidArgument;*out=nullptr;if(std::memcmp(id,IParamValueQueue_iid,16) && std::memcmp(id,FUnknown_iid,16))return kNoInterface;*out=static_cast<IParamValueQueue *>(this);addRef();return kResultOk;}
    uint32 PLUGIN_API addRef() override{return ++refs_;}uint32 PLUGIN_API release() override{return --refs_;}
    ParamID PLUGIN_API getParameterId() override{return id_;}int32 PLUGIN_API getPointCount() override{return 1;}
    tresult PLUGIN_API getPoint(int32 index,int32 &offset,ParamValue &value) override{if(index)return kResultFalse;offset=0;value=value_;return kResultOk;}
    tresult PLUGIN_API addPoint(int32,ParamValue,int32 &) override{return kNotImplemented;}
};
class Changes final:public IParameterChanges {
    uint32 refs_=1;
public:
    std::array<ValueQueue,2> values{ValueQueue{1002,.125},ValueQueue{3014,.5}};
    tresult PLUGIN_API queryInterface(const TUID id,void **out) override{if(!out)return kInvalidArgument;*out=nullptr;if(std::memcmp(id,IParameterChanges_iid,16) && std::memcmp(id,FUnknown_iid,16))return kNoInterface;*out=static_cast<IParameterChanges *>(this);addRef();return kResultOk;}
    uint32 PLUGIN_API addRef() override{return ++refs_;}uint32 PLUGIN_API release() override{return --refs_;}
    int32 PLUGIN_API getParameterCount() override{return 2;}
    IParamValueQueue *PLUGIN_API getParameterData(int32 index) override{return index>=0 && index<2?&values[index]:nullptr;}
    IParamValueQueue *PLUGIN_API addParameterData(const ParamID &,int32 &) override{return nullptr;}
};
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected VST3 calibration module");Instance instance;instance.module=LoadLibraryW(std::filesystem::path(argv[1]).c_str());check(instance.module,"Calibration load failed");
    using Factory=IPluginFactory *(PLUGIN_API *)();const auto get=reinterpret_cast<Factory>(GetProcAddress(instance.module,"GetPluginFactory"));check(get,"Calibration factory missing");instance.factory=get();PClassInfo info{};check(instance.factory->getClassInfo(0,&info)==kResultOk,"Calibration class missing");
    check(instance.factory->createInstance(info.cid,IComponent_iid,reinterpret_cast<void **>(&instance.component))==kResultOk && instance.component->initialize(nullptr)==kResultOk,"Calibration component failed");
    check(instance.component->queryInterface(IEditController_iid,reinterpret_cast<void **>(&instance.controller))==kResultOk,"Calibration controller missing");
    State original;original.values[2]=.75;original.values[16+14]=1;check(instance.component->setState(&original)==kResultOk,"Calibration component state failed");
    check(instance.controller->setParamNormalized(1002,.25)==kResultOk && instance.controller->setParamNormalized(3014,0)==kResultOk,"Controller feedback rejected");
    check(instance.controller->getParamNormalized(1002)==.25 && instance.controller->getParamNormalized(3014)==0,"Controller did not retain GUI values");
    State after;check(instance.component->getState(&after)==kResultOk,"Calibration component state read failed");
    check(after.values==original.values,"Controller feedback changed processor state; SDK requires GUI-only setParamNormalized");
    original.seek(0,IBStream::kIBSeekSet,nullptr);check(instance.controller->setComponentState(&original)==kResultOk,"Controller component-state sync failed");
    check(instance.controller->getParamNormalized(1002)==.75 && instance.controller->getParamNormalized(3014)==1,"Controller component-state sync did not restore GUI values");
    check(instance.component->queryInterface(IAudioProcessor_iid,reinterpret_cast<void **>(&instance.processor))==kResultOk,"Calibration processor missing");
    ProcessSetup setup{};setup.sampleRate=48000;setup.maxSamplesPerBlock=256;setup.symbolicSampleSize=kSample32;setup.processMode=kRealtime;check(instance.processor->setupProcessing(setup)==kResultOk,"Calibration processing setup failed");
    for(int index=0;index<2;++index)check(instance.component->activateBus(kAudio,kInput,index,true)==kResultOk,"Calibration input activation failed");check(instance.component->activateBus(kAudio,kOutput,0,true)==kResultOk && instance.component->setActive(true)==kResultOk,"Calibration output activation failed");instance.processor->setProcessing(true);
    std::array<std::array<float,64>,6> buffers{};buffers[4].fill(42);buffers[5].fill(42);std::array<float *,6> channels{};for(unsigned i=0;i<6;++i)channels[i]=buffers[i].data();AudioBusBuffers inputs[2]{},outputs[1]{};
    for(unsigned i=0;i<2;++i){inputs[i].numChannels=2;inputs[i].channelBuffers32=channels.data()+i*2;}outputs[0].numChannels=2;outputs[0].channelBuffers32=channels.data()+4;
    Changes changes;ProcessData data{};data.symbolicSampleSize=kSample32;data.processMode=kRealtime;data.numInputs=2;data.numOutputs=1;data.inputs=inputs;data.outputs=outputs;data.inputParameterChanges=&changes;data.numSamples=0;
    check(instance.processor->process(data)==kResultOk,"Zero-sample parameter flush rejected");State flushed;check(instance.component->getState(&flushed)==kResultOk && flushed.values[2]==.125 && flushed.values[30]==.5,"Zero-sample flush lost CC/program changes");
    check(instance.controller->getParamNormalized(1002)==.75 && instance.controller->getParamNormalized(3014)==1,"Processor flush wrote controller state directly");for(unsigned channel=4;channel<6;++channel)for(auto value:buffers[channel])check(value==42,"Zero-sample flush wrote audio");
    data.inputParameterChanges=nullptr;data.numSamples=64;
    for(unsigned block=0;block<2;++block){check(instance.processor->process(data)==kResultOk,"Calibration render after flush failed");for(unsigned channel=4;channel<6;++channel)for(auto value:buffers[channel])check(std::abs(double(value)-(block?.02:0))<1e-7,"Zero-sample flush advanced latency or failed to reach audio");}
    std::cout<<"PASS VST3 calibration controller isolation: GUI feedback cannot change processor CC/program state; component-state sync restores GUI only; zero-sample flush applies processor values without audio/latency advancement\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
