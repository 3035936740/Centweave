// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// SDK-interface-only calibration module, not a distributed instrument.
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivstevents.h>
#ifdef CW_MIDI_CC_TEST
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstunits.h>
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include <pluginterfaces/vst/ivstphysicalui.h>
#endif
#include <pluginterfaces/vst/vstspeaker.h>
#include <array>
#include <algorithm>
#include <atomic>
#ifdef CW_DYNAMIC_PROGRAM_TEST
#include <thread>
#endif
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <numbers>
#include <limits>
#include <string>
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef CW_EDITOR_LIFECYCLE_TEST
#include "EditorLifecycleFixture.h"
#include <pluginterfaces/vst/ivsthostapplication.h>
#include <pluginterfaces/vst/ivstmessage.h>
#endif

namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;
constexpr TUID componentId=INLINE_UID(0x43575653,0x54334D55,0x4C544949,0x4E505554);
#ifdef CW_PROGRAM_PRESET_TEST
constexpr TUID controllerId=INLINE_UID(0x43575653,0x54335052,0x45534554,0x4354524C);
#endif
bool same(const void *a,const void *b){return std::memcmp(a,b,16)==0;}
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
std::atomic<bool> moduleActive{false};
#ifdef _WIN64
std::atomic<DWORD> moduleInitCalls{0},moduleExitCalls{0},moduleInitThread{0},moduleExitThread{0};
// Installed before the two SDK owner tasks start and cleared after they join.
using LoadProbe=void (*)(void *,bool);
LoadProbe loadProbe=nullptr;
void *loadProbeContext=nullptr;
#endif
#endif

class Calibration final : public IComponent,public IAudioProcessor
#ifdef CW_MIDI_CC_TEST
    ,public IEditController,public IMidiMapping,public IUnitInfo
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
    ,public INoteExpressionController,public INoteExpressionPhysicalUIMapping
#endif
{
    std::atomic<uint32> refs_{1};
    bool initialized_=false,active_=false;
#ifdef CW_MODE_AUDIT_TEST
    bool offlineAudit_=false;
#endif
    bool controllerRole_=false;
#if defined(_WIN32) && defined(CW_MIDI_CC_TEST)
    bool expandedParameterCapacity_=false;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
    std::atomic<uint32> desiredLatency_{64},reportedLatency_{64};
    std::atomic<unsigned> activationFault_{0};
    unsigned busTitleMode_=0;
    bool reorderedPorts_=false, mainInputOnly_=false, swapPreparedOutputs_=false;
    bool addPreparedOutput_=false, removePreparedOutput_=false;
    bool orderedRestartIssued_=false,resetDelayOnProcessingStart_=false,latencyTitleNotice_=false;
#ifdef _WIN32
    HANDLE restartSignal_=nullptr,restartSignalAck_=nullptr;
    volatile LONG *restartSignalOwner_=nullptr;
    LONG restartSignalOrdinal_=0;
    // Shared slots are the WASAPI thread, the instance serial, then one consumer per track.
    volatile LONG *repeatLatencyOwners_=nullptr;
    LONG repeatLatencyOrdinal_=0;
    std::array<HANDLE,4> repeatLatencySignals_{},repeatLatencyReceipts_{};
    bool restartOnSecondGesture_=false;
    bool restartSignalLatencyOnly_=false,restartSignalToggleLatency_=false;
    std::int64_t restartSignalMinFrame_=0;
    int restartSignalMidiChannel_=-1;
    bool retirementAfterLatencyChange_=false;
    bool requireDefaultActivation_=false,forbidSecondActivation_=false,activatedOnce_=false;
    bool requireStateBeforeDefaultRead_=false,readDefaultState_=false;
    DWORD strictCaptureOwner_=0;
    bool processing_=false;
    bool attachLatencyRestartBank(const wchar_t *name){
        if(controllerRole_)return true;
        const std::wstring base(name);
        if(const auto repeat=OpenFileMappingW(FILE_MAP_WRITE,FALSE,(base+L"-repeat").c_str())){
            repeatLatencyOwners_=static_cast<volatile LONG *>(MapViewOfFile(repeat,FILE_MAP_WRITE,0,0,6*sizeof(LONG)));
            CloseHandle(repeat);
            if(!repeatLatencyOwners_)return false;
            repeatLatencyOrdinal_=InterlockedIncrement(repeatLatencyOwners_+1);
            if(repeatLatencyOrdinal_<=0)return false;
            for(std::size_t track=0;track<repeatLatencySignals_.size();++track){
                const auto slot=base+L"-"+std::to_wstring(track);
                repeatLatencySignals_[track]=OpenEventW(SYNCHRONIZE,FALSE,slot.c_str());
                repeatLatencyReceipts_[track]=OpenEventW(EVENT_MODIFY_STATE,FALSE,(slot+L"-ack").c_str());
                if(!repeatLatencySignals_[track] || !repeatLatencyReceipts_[track])return false;
            }
            return true;
        }
        const auto mapping=OpenFileMappingW(FILE_MAP_WRITE,FALSE,(base+L"-owners").c_str());
        if(!mapping)return false;
        auto *owners=static_cast<volatile LONG *>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,sizeof(LONG)));
        CloseHandle(mapping);
        if(!owners)return false;
        const auto ordinal=InterlockedIncrement(owners);
        UnmapViewOfFile(const_cast<LONG *>(owners));
        if(ordinal<=0)return false;
        if(ordinal>4)return true; // Only the four original processors can consume signals.
        const auto slot=base+L"-"+std::to_wstring(ordinal-1);
        restartSignal_=OpenEventW(SYNCHRONIZE,FALSE,slot.c_str());
        restartSignalAck_=OpenEventW(EVENT_MODIFY_STATE,FALSE,(slot+L"-ack").c_str());
        restartSignalLatencyOnly_=restartSignalToggleLatency_=true;
        return restartSignal_ && restartSignalAck_;
    }
    bool consumeRepeatedLatencyRestart(const ProcessData &data){
        if(!repeatLatencyOwners_ || data.processMode!=kRealtime || !data.processContext ||
           !(data.processContext->state&ProcessContext::kPlaying) ||
           InterlockedCompareExchange(repeatLatencyOwners_,0,0)!=static_cast<LONG>(GetCurrentThreadId()))
            return true;
        for(std::size_t track=0;track<repeatLatencySignals_.size();++track){
            // Track tags are in the fixture's native project state and survive a replacement.
            if(cc_[13]!=double(track+1)/16.)continue;
            auto *consumer=repeatLatencyOwners_+2+track;
            if(InterlockedCompareExchange(consumer,0,0)==repeatLatencyOrdinal_ ||
               WaitForSingleObject(repeatLatencySignals_[track],0)!=WAIT_OBJECT_0)return true;
            if(activeLatency_!=64 && activeLatency_!=128)return false;
            latencyOnActivation_=activeLatency_==64?128:64;
            orderedRestartIssued_=retirementAfterLatencyChange_=true;
            if(!hostHandler_ || hostHandler_->restartComponent(kLatencyChanged)!=kResultOk)return false;
            InterlockedExchange(consumer,repeatLatencyOrdinal_);
            return SetEvent(repeatLatencyReceipts_[track])!=0;
        }
        return true;
    }
#endif
    ParamValue pendingGuiValue_=0,pendingGuiDsp_=0;
    uint32 activeLatency_=64,latencyOnActivation_=0,baseLatency_=64;
    static NoteExpressionTypeID pressureType(int16 channel, bool alternate) {
        return kCustomStart + (alternate ? 32 : 0) + unsigned(channel);
    }
    static NoteExpressionTypeID brightnessType(int16 channel) {
        return channel == 11 ? kCustomStart + 16 : kBrightnessTypeID;
    }
#endif
#ifdef CW_PROGRAM_PRESET_TEST
    double presetColour_=0; // DSP-only preset state, intentionally not a parameter.
#endif
    static constexpr unsigned outputActivationBase=3;
    std::array<bool,7> buses_{};
#ifdef CW_PROGRAM_MULTIBUS_TEST
    bool extended_=true;
    unsigned presetOutputLayout_=0; // Optional three-output preset modes for the replacement fixture.
#else
    bool extended_=false;
#endif
    double rate_=48000,phase_=0,frequency_=440,velocity_=0;
    int32 note_=-1;
#ifdef CW_RUNTIME_LATENCY_TEST
    // A silent companion with established PDC lets tests exercise a direct
    // handoff while the original source still has valid mixer samples queued.
    static constexpr unsigned maximumReserveLatency=4096;
    unsigned reserveLatency_=maximumReserveLatency;
    std::array<std::array<std::array<float,maximumReserveLatency>,2>,4> delay_{};
#else
    std::array<std::array<std::array<float,128>,2>,4> delay_{};
#endif
    unsigned cursor_=0;
#ifdef CW_MIDI_CC_TEST
    std::array<ParamValue,16> cc_{},programs_{};
    double sysexSignal_=0;
    unsigned sysexAccumulator_=0;
#ifdef CW_ACTION_CC_TEST
    bool allSoundOffMuted_=false; // Volatile voice state, not a preset parameter.
#endif
    // The combined test object still models separate processor/controller
    // ownership. SDK setParamNormalized is GUI-only; feeding it into these
    // processor arrays races audio and can replay stale feedback over a new CC.
    std::array<ParamValue,16> controllerCc_{},controllerPrograms_{};
#if defined(CW_DYNAMIC_PROGRAM_TEST) || defined(CW_RUNTIME_LATENCY_TEST) || defined(CW_NATIVE_GESTURE_TEST)
    IComponentHandler *hostHandler_=nullptr; // Borrowed, cleared before host destruction.
#endif
#ifdef CW_DYNAMIC_PROGRAM_TEST
    bool compactPrograms_=false;
    bool splitPacket_=false;
    unsigned presentation_=0,parameterShapeChange_=0;bool titleReentry_=false,titleQueryFailure_=false;
    bool reversedParameterIndices_=false;
    bool remappedMidi_=false;
    bool remapDuringScan_=false,remapScanTrigger_=false;
    double independentSignal_=0,independentController_=0;
    bool malformedMidiBaseline_=false,malformedRefreshPresentation_=false;
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
    std::atomic<bool> pendingProgramRefresh_{false};
    std::atomic<unsigned> pendingProgramRestart_{0};
    bool transientMidiRemap_=false;
#endif
#endif
    struct CcVoice {
        int32 id=-1;
        int16 channel=-1;
        float velocity=0;
        bool released=false,sostenuto=false;
#ifdef CW_RUNTIME_LATENCY_TEST
        double pressure=0,brightness=0,tuning=0;
        double phase=0;
        int16 key=0;
        unsigned tailFrames=0;
#endif
    };
#ifdef CW_RUNTIME_LATENCY_TEST
    static constexpr unsigned recordingTailFrames=10000;
    bool recordingExpressionTail_=false;
#endif
    std::array<CcVoice,128> ccVoices_{};
    tresult applyParameterChanges(IParameterChanges *changes,int32 frame,IParameterChanges *feedback){
            if(changes)for(int32 q=0;q<changes->getParameterCount();++q){
                auto *queue=changes->getParameterData(q);if(!queue)return kResultFalse;
#ifdef CW_DYNAMIC_PROGRAM_TEST
                if(queue->getParameterId()==2006){
                    for(int32 point=0;point<queue->getPointCount();++point){int32 offset=-1;ParamValue value=0;if(queue->getPoint(point,offset,value)!=kResultOk)return kResultFalse;if(offset!=frame)continue;
                        int32 index=0,output=0;auto *reply=feedback?feedback->addParameterData(2006,index):nullptr;
                        if(!reply || reply->addPoint(frame,value,output)!=kResultOk)return kResultFalse;
                    }continue;
                }
                if(queue->getParameterId()==2004){
                    for(int32 point=0;point<queue->getPointCount();++point){int32 offset=-1;ParamValue value=0;if(queue->getPoint(point,offset,value)!=kResultOk)return kResultFalse;if(offset==frame)independentSignal_=value*.01;}
                    continue;
                }
#endif
#ifdef CW_ACTION_CC_TEST
                if(queue->getParameterId()==2096 || queue->getParameterId()==2097 || (queue->getParameterId()>=2120 && queue->getParameterId()<=2127)){
                    const unsigned cc=queue->getParameterId()-2000;
                    for(int32 point=0;point<queue->getPointCount();++point){int32 offset=-1;ParamValue value=0;if(queue->getPoint(point,offset,value)!=kResultOk)return kResultFalse;if(offset!=frame)continue;
                        // Action fixture fault injection: a valid MIDI data
                        // value deliberately rejected by the native processor.
                        if(cc==96 && value==64./127)return kResultFalse;
                        if(cc==96)cc_[2]=std::min(1.,cc_[2]+.25);else if(cc==97)cc_[2]=std::max(0.,cc_[2]-.25);
                        else if(cc==121)cc_[2]=0;else if(cc==122){if(value!=0 && value!=1)return kResultFalse;cc_[15]=value;}
                        else if(cc==120 || cc==123 || cc>=124){for(auto &voice:ccVoices_)if(voice.channel==2)voice={};if(cc==120)allSoundOffMuted_=true;}
                    }continue;
                }
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
                if(queue->getParameterId()==2030){
                    for(int32 point=0;point<queue->getPointCount();++point){
                        int32 offset=-1;ParamValue value=0;
                        if(queue->getPoint(point,offset,value)!=kResultOk)return kResultFalse;
                        if(offset==frame)pendingGuiDsp_=value;
                    }
                    continue;
                }
#endif
                // Test-only automation slots with no effect on the PCM oracle.
                const auto parameter=queue->getParameterId();
                if((parameter>=2000 && parameter<2144) || (parameter>=3016 && parameter<3527))continue;
                const bool program=queue->getParameterId()>=3000 && queue->getParameterId()<3016;
                if(!program && (queue->getParameterId()<1000 || queue->getParameterId()>=1016))return kResultFalse;
                for(int32 point=0;point<queue->getPointCount();++point){int32 offset=-1;ParamValue value=0;
                    if(queue->getPoint(point,offset,value)!=kResultOk)return kResultFalse;
                    if(offset==frame){
                        const unsigned channel=queue->getParameterId()-(program?3000:1000);
#ifdef CW_RUNTIME_LATENCY_TEST
                        if(program && channel==0 && value==1. && programs_[channel]!=value &&
                           cc_[8]==.90625){
                            latencyOnActivation_=activeLatency_==64?128:64;
                            if(!hostHandler_ || hostHandler_->restartComponent(kLatencyChanged)!=kResultOk)
                                return kResultFalse;
                        }
                        if(!program && channel==10 && (cc_[10]>=.5)!=(value>=.5))
                            for(auto &voice:ccVoices_)if(voice.id>=0 && voice.channel==11)
                                voice.sostenuto=value>=.5 && !voice.released;
#endif
                        (program?programs_:cc_)[channel]=value;
#ifdef CW_RUNTIME_LATENCY_TEST
                        if(!program && channel==1 && feedback){
                            int32 index=0,point=0;
                            auto *reply=feedback->addParameterData(1001,index);
                            if(!reply || reply->addPoint(frame,value,point)!=kResultOk)return kResultFalse;
                        }
#endif
#ifdef CW_PROGRAM_BANK_TEST
                        if(program && channel==2)cc_[10]=(std::round(cc_[8]*127)*128+std::round(cc_[9]*127))/16383.;
#endif
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
                        if(program && value==1)pendingProgramRefresh_.store(true,std::memory_order_release);
                        if(program && channel==2 && (value==5./7 || value==6./7))
                            pendingProgramRestart_.store(value==6./7?6:5,std::memory_order_release);
#endif
#ifdef CW_PROGRAM_PRESET_TEST
                        if(program){if(channel==2)cc_[2]=.25+.5*value;presetColour_=.4*value+.01*channel;}
#endif
                    }
                }
            }
        return kResultOk;
    }
#endif
public:
    explicit Calibration(bool controller=false):controllerRole_(controller){}
    ~Calibration(){
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        if(restartSignal_)CloseHandle(restartSignal_);
        if(restartSignalAck_)CloseHandle(restartSignalAck_);
        if(restartSignalOwner_)UnmapViewOfFile(const_cast<LONG *>(restartSignalOwner_));
        for(auto handle:repeatLatencySignals_)if(handle)CloseHandle(handle);
        for(auto handle:repeatLatencyReceipts_)if(handle)CloseHandle(handle);
        if(repeatLatencyOwners_)UnmapViewOfFile(const_cast<LONG *>(repeatLatencyOwners_));
#endif
    }
    tresult PLUGIN_API queryInterface(const TUID id,void **out) override {
        if(!out)return kInvalidArgument;*out=nullptr;
        if(same(id,FUnknown_iid) || same(id,IPluginBase_iid) || same(id,IComponent_iid))*out=static_cast<IComponent*>(this);
        else if(same(id,IAudioProcessor_iid))*out=static_cast<IAudioProcessor*>(this);
#ifdef CW_MIDI_CC_TEST
#ifdef CW_PROGRAM_PRESET_TEST
        else if(!controllerRole_ && (same(id,IEditController_iid) || same(id,IMidiMapping_iid) || same(id,IUnitInfo_iid)))return kNoInterface;
#endif
        else if(same(id,IEditController_iid))*out=static_cast<IEditController*>(this);
        else if(same(id,IMidiMapping_iid))*out=static_cast<IMidiMapping*>(this);
        else if(same(id,IUnitInfo_iid))*out=static_cast<IUnitInfo*>(this);
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        else if(same(id,INoteExpressionController_iid))*out=static_cast<INoteExpressionController*>(this);
        else if(same(id,INoteExpressionPhysicalUIMapping_iid))*out=static_cast<INoteExpressionPhysicalUIMapping*>(this);
#endif
        else return kNoInterface;
        addRef();return kResultOk;
    }
    uint32 PLUGIN_API addRef() override{return ++refs_;}
    uint32 PLUGIN_API release() override{const auto left=--refs_;if(!left)delete this;return left;}
    tresult PLUGIN_API initialize(FUnknown *context) override{
        if(initialized_)return kResultFalse;
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN64)
        if(loadProbe)loadProbe(loadProbeContext,false);
#endif
#ifdef CW_EDITOR_VST3_TEST
        IHostApplication *host=nullptr;
        if(!context || context->queryInterface(IHostApplication_iid,reinterpret_cast<void **>(&host))!=kResultOk ||
           !host)return kResultFalse;
        IMessage *message=nullptr;
        IAttributeList *standalone=nullptr;
        TUID messageId{},attributeId{};
        std::memcpy(messageId,IMessage_iid,sizeof(TUID));
        std::memcpy(attributeId,IAttributeList_iid,sizeof(TUID));
        const bool hasMessage=host->createInstance(messageId,messageId,reinterpret_cast<void **>(&message))==kResultOk && message;
        const bool hasStandalone=host->createInstance(attributeId,attributeId,reinterpret_cast<void **>(&standalone))==kResultOk && standalone;
        host->release();
        if(standalone)standalone->release();
        if(!hasMessage || !hasStandalone){if(message)message->release();return kResultFalse;}
        message->setMessageID("editor-settings");
        auto *attributes=message->getAttributes();
        if(!attributes || !message->getMessageID() || std::strcmp(message->getMessageID(),"editor-settings")){
            message->release();return kResultFalse;
        }
        attributes->addRef();
        const TChar name[]{u'A',u'\u03a9',0};
        std::array<unsigned char,3> binary{1,0,2};
        const bool stored=attributes->setInt("width",960)==kResultOk &&
            attributes->setFloat("scale",1.25)==kResultOk && attributes->setString("label",name)==kResultOk &&
            attributes->setBinary("payload",binary.data(),static_cast<uint32>(binary.size()))==kResultOk;
        binary.fill(0);
        message->release();
        int64 width=0;
        double scale=0;
        TChar label[3]{};
        const void *payload=nullptr;
        uint32 bytes=0;
        const std::array<unsigned char,3> original{1,0,2};
        const bool read=stored && attributes->getInt("width",width)==kResultOk && width==960 &&
            attributes->getFloat("scale",scale)==kResultOk && scale==1.25 &&
            attributes->getString("label",label,sizeof(label))==kResultOk && !std::memcmp(label,name,sizeof(label)) &&
            attributes->getBinary("payload",payload,bytes)==kResultOk && bytes==original.size() &&
            !std::memcmp(payload,original.data(),original.size()) && attributes->getInt("scale",width)!=kResultOk;
        attributes->release();
        if(!read)return kResultFalse;
#else
        (void)context;
#endif
#if defined(_WIN32) && defined(CW_MIDI_CC_TEST)
        expandedParameterCapacity_=std::getenv("CENTWEAVE_TEST_VST3_CC_CAPACITY")!=nullptr;
#ifdef CW_DYNAMIC_PROGRAM_TEST
        splitPacket_=std::getenv("CENTWEAVE_TEST_VST3_SPLIT_PACKET")!=nullptr;
        if(splitPacket_)extended_=expandedParameterCapacity_=true;
#endif
#endif
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        // The desktop probe can sweep the established PDC of its muted
        // companion without changing the four active layout/latency fixtures.
        if(const auto *value=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_DIRECT_PDC")){
            char *end=nullptr;
            const auto frames=std::strtoul(value,&end,10);
            if(end!=value && !*end && frames>=256 && frames<=maximumReserveLatency)
                reserveLatency_=unsigned(frames);
        }
        recordingExpressionTail_=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RECORDING_EXPRESSION_TAIL",nullptr,0)!=0;
        resetDelayOnProcessingStart_=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESET_DELAY_ON_PROCESSING",nullptr,0)!=0;
        latencyTitleNotice_=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_LATENCY_TITLES",nullptr,0)!=0;
        requireDefaultActivation_=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_REQUIRE_DEFAULT_ACTIVATION",nullptr,0)!=0;
        forbidSecondActivation_=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_FORBID_SECOND_ACTIVATION",nullptr,0)!=0;
        requireStateBeforeDefaultRead_=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_REQUIRE_STATE_BEFORE_DEFAULT_READ",nullptr,0)!=0;
        if(GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_STRICT_STOPPED_CAPTURE",nullptr,0)){
            strictCaptureOwner_=GetCurrentThreadId();
            resetDelayOnProcessingStart_=true;
        }
        wchar_t controlName[128]{};
        const auto bankLength=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_LATENCY_BANK",controlName,128);
        if(bankLength && (bankLength>=128 || !attachLatencyRestartBank(controlName)))return kResultFalse;
        const auto signalLength=bankLength?0:GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",controlName,128);
        if(signalLength && signalLength+6<128){
            restartSignalLatencyOnly_=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL_LATENCY",nullptr,0)!=0;
            restartSignal_=OpenEventW(SYNCHRONIZE,FALSE,controlName);
            std::memcpy(controlName+signalLength,L"-ack",sizeof(L"-ack"));
            restartSignalAck_=OpenEventW(EVENT_MODIFY_STATE,FALSE,controlName);
            if(!restartSignal_ || !restartSignalAck_)return kResultFalse;
            wchar_t minimum[24]{};
            const auto length=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_MIN_FRAME",minimum,24);
            if(length && length<24)restartSignalMinFrame_=_wtoi64(minimum);
            wchar_t channel[4]{};
            const auto channelLength=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",channel,4);
            if(channelLength && channelLength<4)restartSignalMidiChannel_=_wtoi(channel);
            std::memcpy(controlName+signalLength,L"-owner",sizeof(L"-owner"));
            if(const auto owner=OpenFileMappingW(FILE_MAP_WRITE,FALSE,controlName)){
                const bool oldest=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_OLDEST",nullptr,0)!=0;
                wchar_t gesture[2]{};
                const bool gestureProbe=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_ON_SECOND_GESTURE",gesture,2)==1;
                restartOnSecondGesture_=gestureProbe && gesture[0]==L'1';
                const auto slots=gestureProbe?8:oldest?4:1;
                restartSignalOwner_=static_cast<volatile LONG *>(MapViewOfFile(owner,FILE_MAP_WRITE,0,0,slots*sizeof(LONG)));
                CloseHandle(owner);
                if(!restartSignalOwner_)return kResultFalse;
                if(oldest)restartSignalOrdinal_=InterlockedIncrement(restartSignalOwner_+1);
            }
        }
        const auto length=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_OUTPUT_CONTROL",controlName,128);
        if(length && length<128){
            const auto mapping=OpenFileMappingW(FILE_MAP_WRITE,FALSE,controlName);
            if(!mapping)return kResultFalse;
            auto *mode=static_cast<volatile LONG *>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,sizeof(LONG)));
            if(!mode){CloseHandle(mapping);return kResultFalse;}
            const auto outputMode=InterlockedCompareExchange(mode,0,0);
            UnmapViewOfFile(const_cast<LONG *>(mode));
            CloseHandle(mapping);
            swapPreparedOutputs_=outputMode==1 || outputMode==2;
            addPreparedOutput_=outputMode==2;
            removePreparedOutput_=outputMode==3;
            if(outputMode==4){
                baseLatency_=32;
                desiredLatency_=reportedLatency_=baseLatency_;
            }
        }
#endif
        initialized_=true;
        return kResultOk;
    }
    tresult PLUGIN_API terminate() override{
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        if(retirementAfterLatencyChange_ &&
           GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_SLOW_RESTART_EXIT",nullptr,0))
            Sleep(GetEnvironmentVariableW(L"CENTWEAVE_TEST_DEVICE_RETIREMENT_BURST",nullptr,0)?300:100);
#endif
        initialized_=false;return kResultOk;
    }
    tresult PLUGIN_API getControllerClassId(TUID id) override{
#ifdef CW_PROGRAM_PRESET_TEST
        std::memcpy(id,controllerId,16);return kResultOk;
#else
        return kResultFalse;
#endif
    }
    tresult PLUGIN_API setIoMode(IoMode) override{return kResultOk;}
    int32 PLUGIN_API getBusCount(MediaType type,BusDirection dir) override{
#ifdef CW_PROGRAM_MULTIBUS_TEST
        if(type==kAudio && dir==kOutput && presetOutputLayout_)return 3;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(type==kAudio)return dir==kInput?(mainInputOnly_?1:3):(addPreparedOutput_?4:removePreparedOutput_?2:3);
#endif
        return type==kAudio?(dir==kInput?(extended_?0:2):(extended_?2:1)):(dir==kInput?1:0);
    }
    tresult PLUGIN_API getBusInfo(MediaType type,BusDirection dir,int32 index,BusInfo &info) override{
        if(index<0 || index>=getBusCount(type,dir))return kInvalidArgument;
        info={};info.mediaType=type;info.direction=dir;info.channelCount=type==kAudio?2:1;
#ifdef CW_MIDI_CC_TEST
        if(type==kEvent)info.channelCount=16;
#endif
        info.busType=index==0?kMain:kAux;info.flags=index==0?BusInfo::kDefaultActive:0;
        const char16_t *name=type==kEvent?u"Notes":dir==kOutput?(index?u"Auxiliary output":u"Output"):index?u"Sidechain":u"Main";
#ifdef CW_PROGRAM_MULTIBUS_TEST
        if(type==kAudio && dir==kOutput && index && presetOutputLayout_){
            const bool first=(index==1)!=(presetOutputLayout_==2);
            name=first?u"Auxiliary output":u"Second output";
        }
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(type==kAudio && index>0){
            const bool first=(index==1)!=(cc_[6]!=.6875 && reportedLatency_.load(std::memory_order_acquire)==128);
            const bool sidechain=first!=(reorderedPorts_ ^ (dir==kOutput && swapPreparedOutputs_));
            name=dir==kInput?(sidechain?u"Sidechain":u"Key input"):(sidechain?u"Auxiliary output":u"Second output");
            if(dir==kOutput && removePreparedOutput_)name=u"Auxiliary output";
            if(dir==kOutput && index==3)name=u"New auxiliary output";
            if(dir==kInput && !sidechain && (reorderedPorts_ || index==1))info.busType=kMain;
        }
        if(type==kAudio && busTitleMode_){
            name=dir==kInput?u"Renamed input":u"Renamed output";
            if(dir==kOutput && index==1){
                // Exercise a UTF-8 name longer than the old worker buffer.
                for(unsigned i=0;i<100;++i)info.name[i]=TChar(0x97f3);
                return kResultOk;
            }
            if(busTitleMode_==2 && dir==kInput && index==1)info.channelCount=1;
        }
#endif
        for(unsigned i=0;name[i] && i<127;++i)info.name[i]=TChar(name[i]);return kResultOk;
    }
    tresult PLUGIN_API getRoutingInfo(RoutingInfo&,RoutingInfo&) override{return kNotImplemented;}
    tresult PLUGIN_API activateBus(MediaType type,BusDirection dir,int32 index,TBool state) override{
        if(index<0 || index>=getBusCount(type,dir))return kInvalidArgument;
        if(type==kAudio)buses_[dir==kInput?index:outputActivationBase+index]=state!=0;return kResultOk;
    }
    tresult PLUGIN_API setActive(TBool state) override{
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        // The retiring component must activate once more to serialize its
        // pending hard latency change. A reserved replacement has no such request.
        if(state && activatedOnce_ && (forbidSecondActivation_ ||
            (GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESERVE_SINGLE_ACTIVATION",nullptr,0) &&
             !(orderedRestartIssued_ && latencyOnActivation_))))
            return kResultFalse;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        const auto fault=activationFault_.load(std::memory_order_acquire);
        if((state && fault==2) || (!state && fault==1))return kResultFalse;
#endif
        if(state){
            if(!initialized_)return kResultFalse;
            for(int i=0;i<getBusCount(kAudio,kInput);++i)if(!buses_[i])return kResultFalse;
            for(int i=0;i<getBusCount(kAudio,kOutput);++i)if(!buses_[outputActivationBase+i])return kResultFalse;
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
            activatedOnce_=true;
#endif
        }
#ifdef CW_RUNTIME_LATENCY_TEST
        if(state){
            if(orderedRestartIssued_ && latencyOnActivation_ && cc_[15]==.9921875){
                // The full-budget mode is part of the fixture's saved state.
                // Commit its exit on the owner thread alongside the new latency.
                cc_[15]=controllerCc_[15]=0;
            }
            orderedRestartIssued_=false;
            if(latencyOnActivation_){
                cc_[2]=latencyOnActivation_==128?.25:.75;
                controllerCc_[2]=cc_[2]; // The controller publishes the committed latency setting.
                desiredLatency_.store(latencyOnActivation_);
                reportedLatency_.store(latencyOnActivation_);
                latencyOnActivation_=0;
            }
            activeLatency_=reportedLatency_.load(std::memory_order_acquire);
        }
#endif
        active_=state!=0;if(state){delay_={};cursor_=0;phase_=0;note_=-1;velocity_=0;}return kResultOk;
    }
    tresult PLUGIN_API setState(IBStream *stream) override{
#ifdef CW_MIDI_CC_TEST
#ifdef CW_PROGRAM_PRESET_TEST
        if(controllerRole_){
            std::array<ParamValue,32> state{};int32 bytes=0;
            if(!stream || stream->read(state.data(),sizeof(state),&bytes)!=kResultOk || bytes!=sizeof(state))return kResultFalse;
            for(auto value:state)if(!std::isfinite(value) || value<0 || value>1)return kResultFalse;
            std::copy_n(state.begin(),16,controllerCc_.begin());std::copy_n(state.begin()+16,16,controllerPrograms_.begin());return kResultOk;
        }
        std::array<ParamValue,33> state{};
#else
#if defined(CW_RUNTIME_LATENCY_TEST)
        std::array<ParamValue,34> state{};int32 bytes=0;
#elif defined(CW_SYSEX_STATE_TEST) || defined(CW_PROGRAM_HISTORY_RESCAN_TEST)
        std::array<ParamValue,33> state{};int32 bytes=0;
#else
        std::array<ParamValue,32> state{};int32 bytes=0;
#endif
#endif
#ifdef CW_PROGRAM_PRESET_TEST
        int32 bytes=0;
#endif
        if(active_ || !stream || stream->read(state.data(),sizeof(state),&bytes)!=kResultOk || bytes!=sizeof(state))return kResultFalse;
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        if((requireDefaultActivation_ && !activatedOnce_) ||
           (requireStateBeforeDefaultRead_ && readDefaultState_))return kResultFalse;
#endif
        for(auto value:state)if(!std::isfinite(value) || value<0 || value>1)return kResultFalse;
        std::copy_n(state.begin(),16,cc_.begin());std::copy_n(state.begin()+16,16,programs_.begin());controllerCc_=cc_;controllerPrograms_=programs_;
#ifdef CW_PROGRAM_MULTIBUS_TEST
        presetOutputLayout_=cc_[6]==.875?(cc_[5]==.5?2:1):0;
#endif
#ifdef CW_BANK_LIST_RESCAN_TEST
        compactPrograms_=controllerCc_[8]>0 && controllerCc_[9]==0;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        const auto latency=cc_[15]==.9921875?reserveLatency_:cc_[2]>0 && cc_[2]<.5?128u:baseLatency_;desiredLatency_.store(latency);reportedLatency_.store(latency);
        activationFault_.store(cc_[4]>.8?2:cc_[4]>=.5?1:0);
        reorderedPorts_=cc_[5]==.5;
        mainInputOnly_=cc_[5]==.25;
        pendingGuiValue_=state[32];pendingGuiDsp_=state[33];
#endif
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
        compactPrograms_=state[32]>.5;
        remappedMidi_=state[32]==.25 || state[32]==.75;
        pendingProgramRefresh_.store(false,std::memory_order_relaxed);
        pendingProgramRestart_.store(0,std::memory_order_relaxed);
        transientMidiRemap_=false;
#endif
#ifdef CW_SYSEX_STATE_TEST
        if(state[32]>=1)return kResultFalse;
        sysexAccumulator_=unsigned(std::lround(state[32]*16384));sysexSignal_=sysexAccumulator_/16384.*.05;
#endif
#ifdef CW_PROGRAM_PRESET_TEST
        presetColour_=state[32];
#endif
        return kResultOk;
#else
        std::array<uint32,2> value{};int32 read=0;
        if(active_ || !stream || stream->read(value.data(),sizeof(value),&read)!=kResultOk || read!=sizeof(value) || value[0]!=0x43574131 || value[1]>1)return kResultFalse;
        extended_=value[1]!=0;buses_={};return kResultOk;
#endif
    }
    tresult PLUGIN_API getState(IBStream *stream) override{
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        // This probe expects the host to restore the caller's stopped state before serialization.
        if(strictCaptureOwner_ && (processing_ || GetCurrentThreadId()!=strictCaptureOwner_))return kResultFalse;
        if(requireStateBeforeDefaultRead_ && !activatedOnce_)readDefaultState_=true;
        if(GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_REJECT_NATIVE_SAVE",nullptr,0))return kResultFalse;
#endif
#ifdef CW_MIDI_CC_TEST
#ifdef CW_PROGRAM_PRESET_TEST
        if(controllerRole_){
            std::array<ParamValue,32> state{};std::copy(controllerCc_.begin(),controllerCc_.end(),state.begin());std::copy(controllerPrograms_.begin(),controllerPrograms_.end(),state.begin()+16);
            int32 bytes=0;return stream && stream->write(state.data(),sizeof(state),&bytes)==kResultOk && bytes==sizeof(state)?kResultOk:kResultFalse;
        }
        std::array<ParamValue,33> state{};state[32]=presetColour_;std::copy(cc_.begin(),cc_.end(),state.begin());std::copy(programs_.begin(),programs_.end(),state.begin()+16);
#else
#if defined(CW_RUNTIME_LATENCY_TEST)
        std::array<ParamValue,34> state{};state[32]=pendingGuiValue_;state[33]=pendingGuiDsp_;
#elif defined(CW_SYSEX_STATE_TEST) || defined(CW_PROGRAM_HISTORY_RESCAN_TEST)
        std::array<ParamValue,33> state{};
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
        // Keep the original 0/1 encoding for the unremapped list states.
        state[32]=remappedMidi_?(compactPrograms_?.75:.25):(compactPrograms_?1.:0.);
#else
        state[32]=sysexAccumulator_/16384.;
#endif
#else
        std::array<ParamValue,32> state{};
#endif
        std::copy(cc_.begin(),cc_.end(),state.begin());std::copy(programs_.begin(),programs_.end(),state.begin()+16);
#endif
        int32 bytes=0;return stream && stream->write(state.data(),sizeof(state),&bytes)==kResultOk && bytes==sizeof(state)?kResultOk:kResultFalse;
#else
        std::array<uint32,2> value{0x43574131,extended_?1u:0u};int32 written=0;
        return stream && stream->write(value.data(),sizeof(value),&written)==kResultOk && written==sizeof(value)?kResultOk:kResultFalse;
#endif
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement *inputs,int32 numIns,SpeakerArrangement *outputs,int32 numOuts) override{
        if(numIns!=getBusCount(kAudio,kInput) || numOuts!=getBusCount(kAudio,kOutput) || (numIns && !inputs) || !outputs)return kResultFalse;
        for(int32 i=0;i<numIns;++i)if(inputs[i]!=SpeakerArr::kStereo)return kResultFalse;
        for(int32 i=0;i<numOuts;++i)if(outputs[i]!=SpeakerArr::kStereo)return kResultFalse;
        return kResultTrue;
    }
    tresult PLUGIN_API getBusArrangement(BusDirection dir,int32 index,SpeakerArrangement &arr) override{
        if(index<0 || index>=getBusCount(kAudio,dir))return kInvalidArgument;
        arr=SpeakerArr::kStereo;
#ifdef CW_RUNTIME_LATENCY_TEST
        if(busTitleMode_==3 && dir==kOutput && index==1)arr=SpeakerArr::kStereoSurround;
#endif
        return kResultOk;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override{return size==kSample32?kResultTrue:kResultFalse;}
    uint32 PLUGIN_API getLatencySamples() override{
#ifdef CW_RUNTIME_LATENCY_TEST
        return activeLatency_; // SDK requires the new latency after reactivation.
#else
        return extended_?128:64;
#endif
    }
    tresult PLUGIN_API setupProcessing(ProcessSetup &setup) override{
        if(active_ || setup.symbolicSampleSize!=kSample32 || setup.maxSamplesPerBlock>256 || setup.sampleRate<=0)return kResultFalse;
#ifdef CW_MODE_AUDIT_TEST
        offlineAudit_=setup.processMode==kOffline;
#endif
        rate_=setup.sampleRate;return kResultOk;
    }
    // Deliberately exercise the SDK's optional default notification behavior.
    tresult PLUGIN_API setProcessing(TBool [[maybe_unused]] state) override{
#ifdef CW_DYNAMIC_PROGRAM_TEST
        // A transport panic can stop processing between two segments of one
        // worker packet. Invalidate the mapping before its next mapped edit.
        if(!state && splitPacket_ && cc_[5]==.875){
            cc_[5]=.5;
            return hostHandler_?hostHandler_->restartComponent(kIoChanged):kResultFalse;
        }
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(state && resetDelayOnProcessingStart_){delay_={};cursor_=0;}
#ifdef _WIN32
        if(strictCaptureOwner_){
            if(!active_ || processing_==(state!=0))return kResultFalse;
            processing_=state!=0;
            return kResultOk;
        }
#endif
#endif
        return kNotImplemented;
    }
    tresult PLUGIN_API process(ProcessData &data) override{
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        if(!moduleActive.load(std::memory_order_acquire))return kResultFalse;
        if(strictCaptureOwner_ && (!processing_ || GetCurrentThreadId()==strictCaptureOwner_))return kResultFalse;
#endif
        if(!active_ || data.symbolicSampleSize!=kSample32 || data.numInputs!=getBusCount(kAudio,kInput) || data.numOutputs!=getBusCount(kAudio,kOutput) || data.numSamples<0 || data.numSamples>256)return kResultFalse;
        if((data.numInputs && !data.inputs) || !data.outputs)return kInvalidArgument;
        for(int bus=0;bus<data.numInputs;++bus)if(data.inputs[bus].numChannels!=2 || !data.inputs[bus].channelBuffers32)return kResultFalse;
        for(int bus=0;bus<data.numOutputs;++bus)if(data.outputs[bus].numChannels!=2 || !data.outputs[bus].channelBuffers32)return kResultFalse;
#ifdef CW_MIDI_CC_TEST
        // SDK ProcessData permits numSamples=0 to flush parameters. Do not
        // advance audio/latency or depend on a GUI setter changing DSP state.
#ifdef CW_RUNTIME_LATENCY_TEST
        // A component requesting an I/O restart cannot be processed again
        // until the host has replaced or deactivated it.
        if(orderedRestartIssued_)return kResultFalse;
#endif
        if(data.numSamples==0){
            const auto result=applyParameterChanges(data.inputParameterChanges,0,data.outputParameterChanges);
#ifdef CW_RUNTIME_LATENCY_TEST
            if(result==kResultOk && cc_[6]==.78125){
                cc_[6]=.6875;
                orderedRestartIssued_=true;
                return hostHandler_?hostHandler_->restartComponent(kIoChanged):kResultFalse;
            }
#endif
            return result;
        }
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(cc_[2]==0)cc_[2]=.25; // One DSP-originated configuration change.
#endif
        // The host must provide separate input storage: process is allowed to read
        // both inputs after writing output, so input/output aliasing is detectable.
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        LONG secondGestureFrame=-1;
#endif
        for(int frame=0;frame<data.numSamples;++frame){
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
            const auto previousGain=cc_[12];
#endif
#ifdef CW_MIDI_CC_TEST
            if(applyParameterChanges(data.inputParameterChanges,frame,data.outputParameterChanges)!=kResultOk)return kResultFalse;
#endif
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
            if(restartOnSecondGesture_ && previousGain==.75 && cc_[12]==.625 && data.processContext){
                const auto position=data.processContext->projectTimeSamples+frame;
                if(position>=0 && position<=INT32_MAX)secondGestureFrame=static_cast<LONG>(position);
            }
#endif
            if(data.inputEvents)for(int32 i=0;i<data.inputEvents->getEventCount();++i){
                Event event{};if(data.inputEvents->getEvent(i,event)!=kResultOk || event.sampleOffset!=frame)continue;
                #ifdef CW_MIDI_CC_TEST
                if(event.type==Event::kDataEvent){
                    const auto &e=event.data;
                    if(event.busIndex || e.type!=DataEvent::kMidiSysEx || !e.bytes || e.size<3 || e.size>16384 || e.bytes[0]!=0xf0 || e.bytes[e.size-1]!=0xf7)return kResultFalse;
                    unsigned sum=0;for(unsigned j=1;j+1<e.size;++j){if(e.bytes[j]>=128)return kResultFalse;sum=(sum*33+e.bytes[j])&16383;}
#ifdef CW_SYSEX_STATE_TEST
                    sum=(sum+unsigned(std::lround(cc_[2]*127))*13+unsigned(std::lround(programs_[2]*7))*37)&16383;
#endif
                    sysexAccumulator_=(sysexAccumulator_*17+sum)&16383;
                    sysexSignal_=double(sysexAccumulator_)/16384*.05;
                }else if(event.type==Event::kNoteOnEvent){
                    if(event.noteOn.channel<0 || event.noteOn.channel>15)return kResultFalse;
                    auto free=std::find_if(ccVoices_.begin(),ccVoices_.end(),[](const auto &v){return v.id<0;});if(free==ccVoices_.end())return kResultFalse;
                    *free={event.noteOn.noteId,event.noteOn.channel,event.noteOn.velocity};
#ifdef CW_RUNTIME_LATENCY_TEST
                    if(recordingExpressionTail_)free->key=event.noteOn.pitch;
                    if(event.noteOn.channel==11 && event.noteOn.velocity==.75f && data.outputParameterChanges){
                        int32 index=0;
                        auto *feedback=data.outputParameterChanges->addParameterData(1015,index);
                        if(!feedback || feedback->addPoint(frame,cc_[11],index)!=kResultOk)return kResultFalse;
                    }
                    if(event.noteOn.channel==0 && event.noteOn.velocity==.625f && data.outputParameterChanges){
                        int32 index=0;
                        auto *feedback=data.outputParameterChanges->addParameterData(1013,index);
                        if(!feedback || feedback->addPoint(frame,cc_[0],index)!=kResultOk)return kResultFalse;
                    }
                    if(event.noteOn.channel==6 && event.noteOn.velocity==.5f && data.outputParameterChanges){
                        int32 index=0;
                        auto *feedback=data.outputParameterChanges->addParameterData(1012,index);
                        if(!feedback || feedback->addPoint(frame,cc_[6],index)!=kResultOk)return kResultFalse;
                    }
#endif
#ifdef CW_ACTION_CC_TEST
                    if(event.noteOn.channel==2)allSoundOffMuted_=false;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
                }else if(event.type==Event::kNoteExpressionValueEvent){
                    const auto &expression=event.noteExpressionValue;
                    auto found=std::find_if(ccVoices_.begin(),ccVoices_.end(),
                        [&](const auto &v){return v.id==expression.noteId;});
                    if(found==ccVoices_.end())return kResultFalse;
                    if(expression.typeId==pressureType(found->channel, cc_[12]==.3125))
                        found->pressure=expression.value;
                    else if(expression.typeId==brightnessType(found->channel))
                        found->brightness=expression.value;
                    else if(expression.typeId==kTuningTypeID && cc_[13]==.3125)
                        found->tuning=expression.value-.5;
                    else return kResultFalse;
#endif
                }else if(event.type==Event::kNoteOffEvent){
                    auto found=std::find_if(ccVoices_.begin(),ccVoices_.end(),[&](const auto &v){return v.id==event.noteOff.noteId && v.channel==event.noteOff.channel;});
                    if(found==ccVoices_.end())return kResultFalse;
#ifdef CW_RUNTIME_LATENCY_TEST
                    if(recordingExpressionTail_){found->tailFrames=recordingTailFrames;continue;}
                    if(found->channel==11 && (cc_[14]>=64./127 || found->sostenuto)){found->released=true;continue;}
#endif
                    *found={};
                }
#else
                if(event.type==Event::kNoteOnEvent){note_=event.noteOn.noteId;velocity_=event.noteOn.velocity;frequency_=440*std::exp2((event.noteOn.pitch-69+event.noteOn.tuning/100.)/12.);phase_=0;}
                else if(event.type==Event::kNoteOffEvent && event.noteOff.noteId==note_){note_=-1;velocity_=0;}
#endif
            }
#ifdef CW_RUNTIME_LATENCY_TEST
            if(cc_[14]<64./127)for(auto &voice:ccVoices_)if(voice.released && !voice.sostenuto)voice={};
#endif
            float generated=note_<0?0.f:float(std::sin(phase_)*velocity_*.07);
#ifdef CW_MIDI_CC_TEST
#ifdef CW_ACTION_CC_TEST
            generated+=float((allSoundOffMuted_?0:cc_[2]*.1)+cc_[11]*.2);
#else
            generated+=float(cc_[2]*.1+cc_[11]*.2);
#endif
#ifdef CW_PROGRAM_BANK_TEST
            generated+=float(cc_[10]*16383*.0001);
#endif
            generated+=float(sysexSignal_);
#ifdef CW_RUNTIME_LATENCY_TEST
            generated+=float(.02*pendingGuiDsp_);
#endif
#ifdef CW_DYNAMIC_PROGRAM_TEST
            generated+=float(independentSignal_);
#endif
#ifdef CW_PROGRAM_PRESET_TEST
            generated+=float(presetColour_*.007);
#endif
            for(unsigned c=0;c<16;++c)generated+=float(programs_[c]*.001*(c+1));
            for(const auto &voice:ccVoices_)if(voice.id>=0){
                generated+=float(cc_[voice.channel]*voice.velocity*(voice.channel==2?.01:voice.channel==11?.02:.04));
#ifdef CW_RUNTIME_LATENCY_TEST
                generated+=float((.02*voice.pressure + .04*voice.brightness + .5*voice.tuning)*voice.velocity);
#endif
            }
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
            if(recordingExpressionTail_){
                generated=0;
                for(auto &voice:ccVoices_)if(voice.id>=0){
                    const auto decay=voice.tailFrames?double(voice.tailFrames)/recordingTailFrames:1.;
                    generated+=float(std::sin(voice.phase)*.1*voice.velocity*decay*cc_[voice.channel]*
                        (1+programs_[voice.channel])*(.5+.5*voice.pressure)*(.5+.5*voice.brightness));
                    voice.phase+=2*std::numbers::pi*440*std::exp2((voice.key-69+240*voice.tuning)/12)/rate_;
                    if(voice.tailFrames && !--voice.tailFrames)voice={};
                }
            }
#endif
#ifdef CW_MODE_AUDIT_TEST
            generated*=offlineAudit_?2:1;
#endif
            if(note_>=0)phase_+=2*std::numbers::pi*frequency_/rate_;
            for(int bus=0;bus<data.numOutputs;++bus)for(unsigned channel=0;channel<2;++channel){
                auto *out=data.outputs[bus].channelBuffers32[channel];if(!out)return kResultFalse;
                float auxiliary=-.25f;
#ifdef CW_PROGRAM_MULTIBUS_TEST
                if(data.processContext && (data.processContext->state&ProcessContext::kCycleActive))auxiliary=-.5f;
#endif
                float value=bus?auxiliary*generated:generated;
#ifdef CW_PROGRAM_MULTIBUS_TEST
                if(bus && presetOutputLayout_)
                    value=(((bus==1)!=(presetOutputLayout_==2))?auxiliary:.5f)*generated;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
                const unsigned sidechain=(activeLatency_==128)!=reorderedPorts_?2:1;
                const unsigned auxiliaryPort=swapPreparedOutputs_?3-sidechain:sidechain;
                if(bus>0)value=(unsigned(bus)==auxiliaryPort?(addPreparedOutput_?-.625f:swapPreparedOutputs_?-.375f:-.25f):.5f)*generated;
                if(bus==1 && removePreparedOutput_)value=-.75f*generated;
#endif
                if(!extended_){
                    const auto *main=data.inputs[0].channelBuffers32[channel];
#ifdef CW_RUNTIME_LATENCY_TEST
                    const auto *aux=mainInputOnly_?nullptr:data.inputs[sidechain].channelBuffers32[channel];
#else
                    const auto *aux=data.inputs[1].channelBuffers32[channel];
#endif
                    if(!main || out==main || out==aux || main==aux)return kResultFalse;
                    value+=.5f*main[frame]+(aux?aux[frame]:0.f);
                }
#ifdef CW_RUNTIME_LATENCY_TEST
                if(cc_[7]==.96875){
                    if(!data.processContext)return kResultFalse;
                    value=bus==0?float(double(data.processContext->projectTimeSamples+frame)/65536.):0.f;
                    // The ramp offset identifies a lower-latency replacement,
                    // including when it was created by the isolated worker.
                    if(bus==0 && baseLatency_==32)value+=.125f;
                    if(cc_[8]==.4375)value*=float(.5+.25*cc_[11]+.25*cc_[12]);
                    if(cc_[15]==.53125){
                        // Distinguish both channel-scoped CC7 values and the
                        // shared manual gain on every output of this fixture.
                        const auto ramp=float(double(data.processContext->projectTimeSamples+frame)/65536.);
                        float held=0;
                        for(const auto &voice:ccVoices_)if(voice.id>=0)held+=float(.02*voice.velocity);
                        const auto gain=float(.25+.25*cc_[6]+.25*cc_[11]+.25*cc_[12]);
                        value=(ramp*gain+held)*(bus==0?1.f:unsigned(bus)==auxiliaryPort?-.25f:.5f);
                    }
                }
#endif
                out[frame]=delay_[bus][channel][cursor_];delay_[bus][channel][cursor_]=value;
            }
#ifdef CW_RUNTIME_LATENCY_TEST
            cursor_=(cursor_+1)%activeLatency_; // Remains fixed until reactivation.
#else
            cursor_=(cursor_+1)%getLatencySamples();
#endif
        }
#ifdef CW_RUNTIME_LATENCY_TEST
        const auto desired=cc_[15]==.9921875?reserveLatency_:cc_[2]>0 && cc_[2]<.5?128u:baseLatency_;desiredLatency_.store(desired,std::memory_order_release);
#ifdef _WIN32
        if(desired!=activeLatency_)retirementAfterLatencyChange_=true;
#endif
        if(cc_[6]==.8125 || cc_[6]==.84375 || cc_[6]==.875){
            // A pending latency is deliberately not part of the snapshot.
            // Only reactivating this component can apply the DSP decision.
            const auto hardRestart=cc_[6]==.875;
#ifdef _WIN32
            retirementAfterLatencyChange_=true;
#endif
            cc_[6]=cc_[6]==.84375?0.:.6875;
            if(data.outputParameterChanges){
                int32 index=0,point=0;
                auto *settled=data.outputParameterChanges->addParameterData(1006,index);
                if(!settled || settled->addPoint(0,cc_[6],point)!=kResultOk)return kResultFalse;
            }
            latencyOnActivation_=activeLatency_==64?128:64;
            if(hardRestart)orderedRestartIssued_=true;
            const int32 flags=kLatencyChanged|(latencyTitleNotice_?kParamTitlesChanged:0);
            if(!hostHandler_ || hostHandler_->restartComponent(flags)!=kResultOk)return kResultFalse;
        }
#ifdef _WIN32
        if(!consumeRepeatedLatencyRestart(data))return kResultFalse;
        if(restartSignal_ && (!restartSignalMinFrame_ || (data.processContext &&
           data.processContext->projectTimeSamples>=restartSignalMinFrame_)) &&
           (restartSignalMidiChannel_<0 || std::any_of(ccVoices_.begin(),ccVoices_.end(),[&](const auto &voice){
               return voice.id>=0 && voice.channel==restartSignalMidiChannel_;
           }))){
            bool matchesOwner=true;
            if(restartSignalOwner_){
                if(restartSignalOrdinal_){
                    // Select the oldest process that rendered this MIDI
                    // channel, regardless of bridge dispatcher scheduling.
                    auto owner=InterlockedCompareExchange(restartSignalOwner_,0,0);
                    while(owner<0 || restartSignalOrdinal_<owner){
                        const auto previous=InterlockedCompareExchange(restartSignalOwner_,restartSignalOrdinal_,owner);
                        if(previous==owner){
                            if(owner>0)InterlockedExchange(restartSignalOwner_+2,owner);
                            owner=restartSignalOrdinal_;
                            break;
                        }
                        owner=previous;
                    }
                    matchesOwner=owner==restartSignalOrdinal_;
                    if(!matchesOwner)InterlockedCompareExchange(restartSignalOwner_+2,restartSignalOrdinal_,0);
                }else{
                    const auto thread=static_cast<LONG>(GetCurrentThreadId());
                    const auto owner=InterlockedCompareExchange(restartSignalOwner_,thread,-1);
                    matchesOwner=owner==-1 || owner==thread;
                }
            }
            if(matchesOwner && WaitForSingleObject(restartSignal_,0)==WAIT_OBJECT_0){
                if(restartSignalLatencyOnly_){
                    // Announce a hard restart from audio without changing a
                    // host parameter, and expose the new latency on activation.
                    if(restartSignalToggleLatency_ && activeLatency_!=64 && activeLatency_!=128)return kResultFalse;
                    latencyOnActivation_=restartSignalToggleLatency_ && activeLatency_==64?128:64;
                    orderedRestartIssued_=true;
                    retirementAfterLatencyChange_=true;
                }
                const int32 flags=restartSignalLatencyOnly_?kLatencyChanged:kIoChanged;
                if(!hostHandler_ || hostHandler_->restartComponent(flags)!=kResultOk)return kResultFalse;
                if(restartOnSecondGesture_ && restartSignalOrdinal_ && data.processContext){
                    const auto end=data.processContext->projectTimeSamples+data.numSamples;
                    if(end<0 || end>INT32_MAX)return kResultFalse;
                    InterlockedExchange(restartSignalOwner_+6,static_cast<LONG>(end));
                    InterlockedIncrement(restartSignalOwner_+7);
                    orderedRestartIssued_=true;
                }
                if(restartSignalOrdinal_)InterlockedExchange(restartSignalOwner_+3,restartSignalOrdinal_);
                SetEvent(restartSignalAck_);
            }
        }
        // The second request comes from the live standby's actual DSP
        // parameter point. A replay or a final receiver must not consume it.
        if(secondGestureFrame>=0 && restartSignalOrdinal_ &&
           restartSignalOrdinal_==InterlockedCompareExchange(restartSignalOwner_+2,0,0) &&
           InterlockedCompareExchange(restartSignalOwner_+3,0,0)>0 &&
           InterlockedCompareExchange(restartSignalOwner_+4,restartSignalOrdinal_,0)==0){
            if(!hostHandler_ || hostHandler_->restartComponent(kIoChanged)!=kResultOk)return kResultFalse;
            InterlockedExchange(restartSignalOwner_+5,secondGestureFrame);
            InterlockedIncrement(restartSignalOwner_+7);
            orderedRestartIssued_=true;
        }
#endif
        if(cc_[6]==.9375 || cc_[6]==119./127){
            cc_[6]=0; // Notify without a latency, layout or serialized-state change.
            if(!hostHandler_ || hostHandler_->restartComponent(kIoChanged)!=kResultOk)return kResultFalse;
        }
        if(cc_[5]==.9375 || cc_[5]==.96875){
#ifdef _WIN32
            if(cc_[5]==.96875){
                wchar_t gateName[96]{};
                const auto length=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_GATE",gateName,96);
                if(!length || length>=96)return kResultFalse;
                const auto gate=OpenEventW(SYNCHRONIZE,FALSE,gateName);
                if(!gate)return kResultFalse;
                const auto signalled=WaitForSingleObject(gate,5000);
                CloseHandle(gate);
                if(signalled!=WAIT_OBJECT_0)return kResultFalse;
            }
#endif
            cc_[5]=.5;
            if(!hostHandler_ || hostHandler_->restartComponent(kIoChanged)!=kResultOk)return kResultFalse;
        }
        activationFault_.store(cc_[4]>.8?2:cc_[4]>=.5?1:0,std::memory_order_release);
        // A transient DSP command requests a rescan, optionally reordering inputs on reload.
        if(cc_[5]==.625 || cc_[5]==.875){
            const auto command=cc_[5];
            cc_[5]=command==.875?.5:.375; // Serialize the result, never the command.
            int32 index=0,point=0;
            auto *queue=data.outputParameterChanges?data.outputParameterChanges->addParameterData(1005,index):nullptr;
            if(!queue || queue->addPoint(0,command,point)!=kResultOk)return kResultFalse;
        }
        if(desired!=reportedLatency_.load(std::memory_order_acquire)){
            int32 index=0,point=0;auto *queue=data.outputParameterChanges?data.outputParameterChanges->addParameterData(1002,index):nullptr;
            if(!queue || queue->addPoint(0,cc_[2],point)!=kResultOk)return kResultFalse;
        }
#endif
        for(int bus=0;bus<data.numOutputs;++bus)data.outputs[bus].silenceFlags=0;return kResultOk;
    }
    uint32 PLUGIN_API getTailSamples() override{
#ifdef CW_RUNTIME_LATENCY_TEST
        if(recordingExpressionTail_)return recordingTailFrames;
#endif
        return getLatencySamples();
    }
#ifdef CW_RUNTIME_LATENCY_TEST
    int32 PLUGIN_API getNoteExpressionCount(int32 bus,int16 channel) override {
        return bus==0 && channel>=0 && channel<16 ? (controllerCc_[13]==.3125?3:2) : 0;
    }
    tresult PLUGIN_API getNoteExpressionInfo(int32 bus,int16 channel,int32 index,
                                            NoteExpressionTypeInfo &info) override {
        if(index<0 || index>=getNoteExpressionCount(bus,channel))return kResultFalse;
        info={};
        if(index==2){
            info.typeId=kTuningTypeID;
            info.valueDesc={.5,0,1,0};
            return kResultOk;
        }
        info.typeId=index==0?pressureType(channel, controllerCc_[12]==.3125):brightnessType(channel);
        info.valueDesc=index==0?NoteExpressionValueDescription{.2,.2,.8,0}
            :channel==11?NoteExpressionValueDescription{.5,.25,.75,0}
                        :NoteExpressionValueDescription{.5,0,1,0};
        return kResultOk;
    }
    tresult PLUGIN_API getNoteExpressionStringByValue(int32,int16,NoteExpressionTypeID,
                                                     NoteExpressionValue,String128) override {
        return kNotImplemented;
    }
    tresult PLUGIN_API getNoteExpressionValueByString(int32,int16,NoteExpressionTypeID,
                                                     const TChar *,NoteExpressionValue &) override {
        return kNotImplemented;
    }
    tresult PLUGIN_API getPhysicalUIMapping(int32 bus,int16 channel,PhysicalUIMapList &list) override {
        if(!getNoteExpressionCount(bus,channel))return kResultFalse;
        for(uint32 i=0;i<list.count;++i){
            auto &mapping=list.map[i];
            if(mapping.physicalUITypeID==kPUIPressure)
                mapping.noteExpressionTypeID=pressureType(channel, controllerCc_[12]==.3125);
            if(channel==11 && mapping.physicalUITypeID==kPUIYMovement)
                mapping.noteExpressionTypeID=brightnessType(channel);
        }
        return kResultOk;
    }
#endif
#ifdef CW_MIDI_CC_TEST
    tresult PLUGIN_API setComponentState(IBStream *stream) override{
#ifdef CW_PROGRAM_PRESET_TEST
        std::array<ParamValue,33> state{};int32 bytes=0;
#else
        std::array<ParamValue,32> state{};int32 bytes=0;
#endif
        if(!stream || stream->read(state.data(),sizeof(state),&bytes)!=kResultOk || bytes!=sizeof(state))return kResultFalse;
        for(auto value:state)if(!std::isfinite(value) || value<0 || value>1)return kResultFalse;
        std::copy_n(state.begin(),16,controllerCc_.begin());std::copy_n(state.begin()+16,16,controllerPrograms_.begin());
#ifdef CW_BANK_LIST_RESCAN_TEST
        compactPrograms_=controllerCc_[8]>0 && controllerCc_[9]==0;
#endif
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(controllerCc_[15]==1)remapDuringScan_=true;
        if(hostHandler_ && hostHandler_->restartComponent(kParamTitlesChanged|kMidiCCAssignmentChanged)!=kResultOk)return kResultFalse;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(controllerCc_[12]==.3125 && hostHandler_)
            return hostHandler_->restartComponent(kNoteExpressionChanged);
#endif
        return kResultOk;
    }
    int32 PLUGIN_API getParameterCount() override{
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(parameterShapeChange_==5)return 177;
#endif
#if defined(_WIN32) && defined(CW_MIDI_CC_TEST)
        // The host queries this for each metadata entry. Read the fixture
        // switch at initialization so it does not distort SDK startup timing.
        if(expandedParameterCapacity_)return 687;
#endif
        return 176;
    }
    tresult PLUGIN_API getParameterInfo(int32 index,ParameterInfo &info) override{
        const auto count=getParameterCount();
        if(index<0 || index>=count)return kInvalidArgument;
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(reversedParameterIndices_)index=count-1-index;
#endif
        info={};info.id=index<16?1000+index:index<160?2000+index-16:3000+index-160;info.flags=ParameterInfo::kCanAutomate;
#ifdef CW_RUNTIME_LATENCY_TEST
        // A safe activation-fault value selects a writable parameter without automation.
        if(info.id==2030 && controllerCc_[4]==.3125)info.flags=0;
#endif
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(index==176){info.id=4000;info.stepCount=0;}
        if(index==0){
            if(titleQueryFailure_){titleQueryFailure_=false;return kResultFalse;}
            if(presentation_==1)info.flags|=ParameterInfo::kIsHidden;
            if(parameterShapeChange_==1)info.stepCount=1;
            if(parameterShapeChange_==2)info.flags|=ParameterInfo::kIsReadOnly;
            if(parameterShapeChange_==3)info.unitId=99;
            if(parameterShapeChange_==4)info.id=4001;
            if(parameterShapeChange_==6)info.defaultNormalizedValue=.5;
            if(titleReentry_){titleReentry_=false;remappedMidi_=!remappedMidi_;if(hostHandler_)hostHandler_->restartComponent(kMidiCCAssignmentChanged);}
        }
#endif
#ifdef CW_HIDDEN_PARAMETER_TEST
        if(index==0)info.flags|=ParameterInfo::kIsHidden;
#endif
#ifdef CW_NATIVE_GESTURE_TEST
        if(info.id>=2007 && info.id<=2009)info.flags|=ParameterInfo::kIsHidden;
#endif
        if(index>=160 && index<176){info.flags|=ParameterInfo::kIsProgramChange;info.stepCount=7;info.unitId=index-159;
#ifdef CW_DYNAMIC_PROGRAM_TEST
            if(compactPrograms_)info.stepCount=3;
#endif
        }
        const char16_t *name=u"CC volume";
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(index==0 && presentation_)name=presentation_==1?u"Presented volume":u"Restored volume";
#endif
        for(unsigned i=0;name[i];++i)info.title[i]=TChar(name[i]);return kResultOk;
    }
    tresult PLUGIN_API getParamStringByValue(ParamID,ParamValue,String128) override{return kNotImplemented;}
    tresult PLUGIN_API getParamValueByString(ParamID,TChar*,ParamValue&) override{return kNotImplemented;}
    ParamValue PLUGIN_API normalizedParamToPlain(ParamID,ParamValue value) override{return value;}
    ParamValue PLUGIN_API plainParamToNormalized(ParamID,ParamValue value) override{return value;}
    ParamValue PLUGIN_API getParamNormalized(ParamID id) override{
#ifdef CW_RUNTIME_LATENCY_TEST
        if(id==2030)return pendingGuiValue_;
#endif
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(id==2004)return malformedRefreshPresentation_?std::numeric_limits<ParamValue>::quiet_NaN():independentController_;
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
        if(id==2000)return compactPrograms_?1:0;
        if(id==2002)return remappedMidi_?1:0;
#endif
        if(id==1002 && malformedMidiBaseline_)return std::numeric_limits<ParamValue>::quiet_NaN();
#endif
        return id>=1000 && id<1016?controllerCc_[id-1000]:id>=3000 && id<3016?controllerPrograms_[id-3000]:0;
    }
    tresult PLUGIN_API setParamNormalized(ParamID id,ParamValue value) override{
        if(!std::isfinite(value) || value<0 || value>1)return kInvalidArgument;
#ifdef CW_NATIVE_GESTURE_TEST
        // Control-thread SDK callback fixture. These inert parameters simulate
        // an editor gesture without calling AppShell capture functions.
        if(id>=2007 && id<=2009){
            if(!hostHandler_)return kResultFalse;
            if(id==2007)return hostHandler_->beginEdit(1002);
            if(id==2009)return hostHandler_->endEdit(1002);
            controllerCc_[2]=value;return hostHandler_->performEdit(1002,value);
        }
#endif
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(id==2000){
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
            // This fixture stores the list choice in the native state.
            const bool compact=value>=.5;
            if(compact==compactPrograms_)return kResultOk;
            compactPrograms_=compact;
#else
            compactPrograms_=true;
#endif
            IUnitHandler *units=nullptr;
            if(!hostHandler_ || hostHandler_->queryInterface(IUnitHandler_iid,reinterpret_cast<void **>(&units))!=kResultOk || !units)return kResultFalse;
            const auto result=units->notifyProgramListChange(100,kAllProgramInvalid);units->release();return result;
        }
        if(id==2001){parameterShapeChange_=1;return hostHandler_?hostHandler_->restartComponent(kParamTitlesChanged):kResultFalse;}
        if(id==2006){presentation_=value>=.5?1:2;return hostHandler_?hostHandler_->restartComponent(kParamTitlesChanged):kResultFalse;}
        if(id>=2007 && id<=2012){parameterShapeChange_=id-2006;return hostHandler_?hostHandler_->restartComponent(kParamTitlesChanged):kResultFalse;}
        if(id==2013){titleReentry_=true;return hostHandler_?hostHandler_->restartComponent(kParamTitlesChanged):kResultFalse;}
        if(id==2014){
            if(value>=.5)presentation_=1;
            else parameterShapeChange_=1;
            return hostHandler_?hostHandler_->restartComponent(kParamTitlesChanged|kLatencyChanged):kResultFalse;
        }
        if(id==2015){titleQueryFailure_=true;return hostHandler_?hostHandler_->restartComponent(kParamTitlesChanged):kResultFalse;}
        if(id==2002){const bool desired=value>=.5;if(desired==remappedMidi_)return kResultOk;remappedMidi_=desired;return hostHandler_?hostHandler_->restartComponent(kMidiCCAssignmentChanged):kResultFalse;}
        if(id==2003){const bool desired=value>=.5;if(desired && !remapScanTrigger_)remapDuringScan_=true;remapScanTrigger_=desired;return kResultOk;}
        if(id==2004){independentController_=value;return kResultOk;}
        if(id==2005){malformedMidiBaseline_=value>=.5;return kResultOk;}
        if(id==2016){malformedRefreshPresentation_=value>=.5;return kResultOk;}
        if(id==2017){reversedParameterIndices_=value>=.5;return kResultOk;}
        if(id==2018 || id==2019 || id==2020){
            if(!hostHandler_)return kResultFalse;
            if(id==2019)parameterShapeChange_=1;
            else presentation_=value>=.5?1:2;
            const int32 flags=kParamTitlesChanged|(id==2020?kMidiCCAssignmentChanged:0);
            tresult reply=kResultFalse;
            std::thread notifier([&]{reply=hostHandler_->restartComponent(flags);});
            notifier.join();
            return reply;
        }
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(id==2030){pendingGuiValue_=value;return kResultOk;}
#endif
        if(id>=2000 && id<2144)return kResultOk;
        if(id>=3000 && id<3016){controllerPrograms_[id-3000]=value;
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
            if(id==3002)if(const auto program=pendingProgramRestart_.exchange(0,std::memory_order_acq_rel)){
                // Program 6 remaps its live instance; Program 5 requests a native rebuild.
                transientMidiRemap_=program==6;
                const auto reason=transientMidiRemap_?kMidiCCAssignmentChanged:kIoChanged;
                return hostHandler_?hostHandler_->restartComponent(reason):kResultFalse;
            }
            if(pendingProgramRefresh_.exchange(false,std::memory_order_acq_rel) && !compactPrograms_){compactPrograms_=true;return hostHandler_?hostHandler_->restartComponent(kParamTitlesChanged):kResultFalse;}
#endif
            return kResultOk;}
        if(id<1000 || id>=1016)return kInvalidArgument;
#ifdef CW_RUNTIME_LATENCY_TEST
        const bool expressionChanged=id==1012 && ((controllerCc_[12]==.3125)!=(value==.3125));
#endif
        controllerCc_[id-1000]=value;
#ifdef CW_BANK_LIST_RESCAN_TEST
        // Deliberately omit notifications: a Bank can silently change the
        // next Program's list. Metadata must be re-read at the Bank boundary.
        if(id==1008 || id==1009)compactPrograms_=controllerCc_[8]>0 && controllerCc_[9]==0;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(expressionChanged)
            return hostHandler_?hostHandler_->restartComponent(kNoteExpressionChanged):kResultFalse;
        if(id==1005 && (value==.625 || value==.875)){
            controllerCc_[5]=value==.875?.5:.375;
            return hostHandler_?hostHandler_->restartComponent(kIoChanged):kResultFalse;
        }
        if(id==1003){
            busTitleMode_=value==0?0:value<.75?1:value<1?3:2;
            return hostHandler_?hostHandler_->restartComponent(kIoTitlesChanged):kResultFalse;
        }
        if(id==1002){
            const auto desired=desiredLatency_.load(std::memory_order_acquire);
            if(desired!=reportedLatency_.exchange(desired,std::memory_order_acq_rel)){
                const int32 flags=kLatencyChanged|(latencyTitleNotice_?kParamTitlesChanged:0);
                return hostHandler_?hostHandler_->restartComponent(flags):kResultFalse;
            }
        }
#endif
        return kResultOk;
    }
    tresult PLUGIN_API setComponentHandler(IComponentHandler *handler) override{
#ifdef CW_NATIVE_GESTURE_TEST
        hostHandler_=handler;
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        hostHandler_=handler;
#endif
#ifdef CW_DYNAMIC_PROGRAM_TEST
        hostHandler_=handler;
        if(handler)return handler->restartComponent(kParamTitlesChanged);
#endif
        return kResultOk;
    }
    IPlugView *PLUGIN_API createView(FIDString) override{
#ifdef CW_EDITOR_LIFECYCLE_TEST
#ifdef CW_NATIVE_GESTURE_TEST
        auto *view=new editor_fixture::View;view->gestureOwner=this;view->gesture=[](void *owner,unsigned action,double value){static_cast<Calibration *>(owner)->setParamNormalized(2006+action,value);};return view;
#else
        return editor_fixture::fault==1?nullptr:new editor_fixture::View;
#endif
#else
        return nullptr;
#endif
    }
    int32 PLUGIN_API getUnitCount() override{return 17;}
    tresult PLUGIN_API getUnitInfo(int32 i,UnitInfo &info) override{
        if(i<0 || i>16)return kInvalidArgument;info={};info.id=i;info.parentUnitId=i?0:kNoParentUnitId;info.programListId=i?99+i:kNoProgramListId;return kResultOk;
    }
    int32 PLUGIN_API getProgramListCount() override{return 16;}
    tresult PLUGIN_API getProgramListInfo(int32 i,ProgramListInfo &info) override{
        if(i<0 || i>=16)return kInvalidArgument;info={};info.id=100+i;info.programCount=8;
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(compactPrograms_)info.programCount=4;
#endif
        return kResultOk;
    }
    tresult PLUGIN_API getProgramName(ProgramListID,int32,String128) override{return kNotImplemented;}
    tresult PLUGIN_API getProgramInfo(ProgramListID,int32,Steinberg::Vst::CString,String128) override{return kNotImplemented;}
    tresult PLUGIN_API hasProgramPitchNames(ProgramListID,int32) override{return kResultFalse;}
    tresult PLUGIN_API getProgramPitchName(ProgramListID,int32,int16,String128) override{return kNotImplemented;}
    UnitID PLUGIN_API getSelectedUnit() override{return kRootUnitId;}
    tresult PLUGIN_API selectUnit(UnitID) override{return kResultOk;}
    tresult PLUGIN_API getUnitByBus(MediaType media,BusDirection direction,int32 bus,int32 channel,UnitID &unit) override{
        if(media!=kEvent || direction!=kInput || bus || channel<0 || channel>=16)return kResultFalse;unit=channel+1;return kResultOk;
    }
    tresult PLUGIN_API setUnitProgramData(int32,int32,IBStream*) override{return kNotImplemented;}
    tresult PLUGIN_API getMidiControllerAssignment(int32 bus,int16 channel,CtrlNumber cc,ParamID &id) override{
#ifdef CW_ACTION_CC_TEST
        if(bus==0 && channel==2 && (cc==96 || cc==97 || (cc>=120 && cc<=127))){id=2000+cc;return kResultOk;}
        if(bus==0 && channel==15 && cc==74){id=2096;return kResultOk;} // Alias the action through an ordinary controller.
#endif
#ifdef CW_LIVE_PARAMETER_PEDAL_TEST
        if(bus==0 && channel==2 && (cc==64 || cc==66)){
#ifdef CW_PROGRAM_PEDAL_MAP_TEST
            id=controllerPrograms_[2]>.5?1003:1002;
#else
            id=1002;
#endif
            return kResultOk;
        }
#endif
#ifdef CW_PROGRAM_BANK_TEST
        if(bus==0 && channel==2 && (cc==0 || cc==32)){id=cc==0?1008:1009;return kResultOk;}
#endif
#ifdef CW_RUNTIME_LATENCY_TEST
        if(bus==0 && channel==6 && cc==96){id=1006;return kResultOk;}
        if(bus==0 && channel==11 && cc==64){id=1014;return kResultOk;}
        if(bus==0 && channel==11 && cc==66){id=1010;return kResultOk;}
        if(bus==0 && (channel==6 || channel==11) && cc==121 && controllerCc_[13]==.3125){id=1008;return kResultOk;}
#endif
        if(bus!=0 || channel<0 || channel>15 || cc!=7)return kResultFalse;
#ifdef CW_DYNAMIC_PROGRAM_TEST
        if(remapDuringScan_ && channel==8){remapDuringScan_=false;remappedMidi_=!remappedMidi_;if(hostHandler_)hostHandler_->restartComponent(kMidiCCAssignmentChanged);}
        bool remapped=remappedMidi_;
#ifdef CW_PROGRAM_HISTORY_RESCAN_TEST
        remapped|=transientMidiRemap_;
#endif
        id=1000+(remapped?(channel+9)%16:channel);
#else
        id=1000+channel;
#endif
        return kResultOk;
    }
#endif
};

class Factory final:public IPluginFactory {
    std::atomic<uint32> refs_{1};
public:
    tresult PLUGIN_API queryInterface(const TUID id,void **out) override{
        if(!out)return kInvalidArgument;*out=nullptr;
        if(!same(id,FUnknown_iid) && !same(id,IPluginFactory_iid))return kNoInterface;
        *out=static_cast<IPluginFactory*>(this);addRef();return kResultOk;
    }
    uint32 PLUGIN_API addRef() override{return ++refs_;}
    uint32 PLUGIN_API release() override{return --refs_;}
    tresult PLUGIN_API getFactoryInfo(PFactoryInfo *info) override{
        if(!info)return kInvalidArgument;*info={};std::strcpy(info->vendor,"BingAlpha");return kResultOk;
    }
    int32 PLUGIN_API countClasses() override{
#ifdef CW_PROGRAM_PRESET_TEST
        return 2;
#else
        return 1;
#endif
    }
    tresult PLUGIN_API getClassInfo(int32 index,PClassInfo *info) override{
#ifdef CW_PROGRAM_PRESET_TEST
        if(index==1 && info){*info={};std::memcpy(info->cid,controllerId,16);info->cardinality=PClassInfo::kManyInstances;std::strcpy(info->category,"Component Controller Class");std::strcpy(info->name,"Centweave independent preset controller");return kResultOk;}
#endif
        if(index || !info)return kInvalidArgument;*info={};std::memcpy(info->cid,componentId,16);
        info->cardinality=PClassInfo::kManyInstances;std::strcpy(info->category,"Audio Module Class");std::strcpy(info->name,"Centweave VST3 Calibration");return kResultOk;
    }
    tresult PLUGIN_API createInstance(FIDString cid,FIDString iid,void **out) override{
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN64)
        if(loadProbe)loadProbe(loadProbeContext,true);
#endif
#ifdef CW_PROGRAM_PRESET_TEST
        if(out && cid && iid && same(cid,controllerId)){
            *out=nullptr;auto *instance=new Calibration(true);const auto result=instance->queryInterface(iid,out);instance->release();return result;
        }
#endif
        if(!out)return kInvalidArgument;*out=nullptr;if(!cid || !iid || !same(cid,componentId))return kNoInterface;
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
        wchar_t gateName[128];
        const auto length=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_FACTORY_PAUSE",gateName,128);
        if(length && length<128)if(const auto gate=OpenEventW(SYNCHRONIZE,FALSE,gateName)){
            const auto paused=WaitForSingleObject(gate,0)==WAIT_OBJECT_0;
            CloseHandle(gate);
            if(paused)return kResultFalse;
        }
#endif
        auto *instance=new Calibration;const auto result=instance->queryInterface(iid,out);instance->release();return result;
    }
};
Factory factory;
}
extern "C" __declspec(dllexport) Steinberg::IPluginFactory *PLUGIN_API GetPluginFactory(){factory.addRef();return &factory;}
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN64)
extern "C" __declspec(dllexport) void SetTestVst3LoadProbe(LoadProbe probe,void *context){
    loadProbeContext=context;
    loadProbe=probe;
}
extern "C" __declspec(dllexport) void ReadTestVst3ModuleLifetime(DWORD *inits,DWORD *exits,
                                                                 DWORD *initThread,DWORD *exitThread){
    *inits=moduleInitCalls.load();
    *exits=moduleExitCalls.load();
    *initThread=moduleInitThread.load();
    *exitThread=moduleExitThread.load();
}
#endif
extern "C" __declspec(dllexport) bool InitDll(){
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
#ifdef _WIN64
    moduleInitThread=GetCurrentThreadId();
    ++moduleInitCalls;
#endif
    wchar_t mode[8]{};
    const auto length=GetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_MODULE_LIFETIME",mode,8);
    // Diagnostic mode isolates premature exit from duplicate initialization.
    if(moduleActive.exchange(true,std::memory_order_acq_rel) &&
       (length!=4 || std::wcscmp(mode,L"exit")!=0))return false;
#endif
    return true;
}
extern "C" __declspec(dllexport) bool ExitDll(){
#if defined(CW_RUNTIME_LATENCY_TEST) && defined(_WIN32)
#ifdef _WIN64
    moduleExitThread=GetCurrentThreadId();
    ++moduleExitCalls;
#endif
    moduleActive.store(false,std::memory_order_release);
#endif
    return true;
}
