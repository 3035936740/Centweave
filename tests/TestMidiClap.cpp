// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Independent SDK-level CC receiver with audible channel-specific calibration.
#include <clap/clap.h>
#ifdef CW_OUTPUT_CONFIGURATION_TEST
#include <clap/ext/audio-ports-config.h>
#endif
#if defined(_WIN32) && (defined(CW_NATIVE_GESTURE_TEST) || defined(CW_PROGRAM_VOICES_TEST))
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef CW_NATIVE_GESTURE_TEST
#include <clap/ext/gui.h>
#endif
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#if defined(CW_PROGRAM_CALLBACK_TEST) || defined(CW_METADATA_RESCAN_TEST) || defined(CW_NATIVE_GESTURE_TEST) || defined(CW_PROGRAM_MULTIBUS_TEST)
#include <atomic>
#endif
#ifdef CW_PROGRAM_CALLBACK_TEST
#include <chrono>
#include <thread>
#endif
#ifdef CW_PROGRAM_VOICES_TEST
#include <clap/ext/tail.h>
#include <clap/ext/latency.h>
#endif
#ifndef CW_PARAMETER_COUNT
#define CW_PARAMETER_COUNT 1
#endif
namespace {
#ifdef CW_PROGRAM_CALLBACK_TEST
std::atomic<unsigned> callbacks{0},concurrentCallbacks{0},processingCalls{0},processingActive{0};
std::atomic<bool> restartNextCallback{false};
std::atomic<const clap_plugin_t *> restartCallbackOwner{nullptr};
std::atomic<bool> rescanFromRestartCallbackOwner{false};
#endif
#ifdef CW_PROGRAM_MULTIBUS_TEST
std::atomic<const clap_host_t *> loopPrerollHost{nullptr};
#endif
const char *features[]={CLAP_PLUGIN_FEATURE_INSTRUMENT,nullptr};
const clap_plugin_descriptor_t descriptor={CLAP_VERSION,"centweave.test.midi-cc","CC calibration","BingAlpha","","","","1","",features};
struct Instance {
#ifdef CW_OUTPUT_CONFIGURATION_TEST
    unsigned outputs=17;
#elif defined(CW_PROGRAM_MULTIBUS_TEST)
    static constexpr unsigned outputs=2;
#else
    static constexpr unsigned outputs=1;
#endif
    const unsigned releaseLength=std::getenv("CENTWEAVE_TEST_RECORDING_TAIL")?10000u:64u;
    const bool releaseGap=[]{
        const auto *mode=std::getenv("CENTWEAVE_TEST_RECORDING_TAIL");
        return mode && !std::strcmp(mode,"infinite");
    }();
#ifdef CW_PROGRAM_MULTIBUS_TEST
    const bool combinedRecordingTail=[] {
        const auto *mode=std::getenv("CENTWEAVE_TEST_RECORDING_TAIL");
        return mode && !std::strcmp(mode,"combined");
    }();
    const bool recordingTailChanges=[] {
        const auto *mode=std::getenv("CENTWEAVE_TEST_RECORDING_TAIL");
        return mode && (!std::strcmp(mode,"dynamic-short") || !std::strcmp(mode,"dynamic-zero"));
    }();
    std::atomic<unsigned> recordingRelease{[] {
        const auto *mode=std::getenv("CENTWEAVE_TEST_RECORDING_TAIL");
        return mode && !std::strcmp(mode,"dynamic-zero")?0u:64u;
    }()};
#endif
    clap_plugin_t plugin{};const clap_host_t *host=nullptr;std::array<double,16> values{},programs{};
    double sysexSignal=0;
#ifdef CW_MODE_AUDIT_TEST
    bool offlineAudit=false;
#endif
    unsigned sysexAccumulator=0;
    const bool nativeReleaseOnly=std::getenv("CENTWEAVE_TEST_CLAP_NATIVE_RELEASE_ONLY")!=nullptr;
    const bool nativeOnly=[]{
        const auto *mode=std::getenv("CENTWEAVE_TEST_CLAP_NATIVE_RELEASE_ONLY");
        return mode && !std::strcmp(mode,"no-midi");
    }();
#ifdef CW_METADATA_RESCAN_TEST
    std::atomic<bool> metadataRequested{false},metadataPending{false},metadataChanged{false};
    std::atomic<unsigned> presentationPending{0},presentationInfo{0},dynamicTail{0};
    bool extendTailOnRelease=false;
    void updateTail(unsigned samples){
        dynamicTail.store(samples,std::memory_order_relaxed);
        if(auto *tail=static_cast<const clap_host_tail_t *>(host->get_extension(host,CLAP_EXT_TAIL)))tail->changed(host);
    }
#endif
    struct Voice {int id=-1,channel=-1,key=-1;double velocity=0;
#ifdef CW_PROGRAM_VOICES_TEST
        double phase=0,hz=440,pressureGain=1,brightnessGain=1;unsigned release=0;bool keyDown=true,sostenuto=false;
#endif
    };std::array<Voice,128> voices{};
#ifdef CW_PROGRAM_VOICES_TEST
    std::array<float,CW_PROGRAM_VOICE_LATENCY
#ifdef CW_PROGRAM_INPUT_FAILURE_TEST
        *2
#endif
        > delay{};unsigned cursor=0;double rate=48000;
    unsigned activeLatency=CW_PROGRAM_VOICE_LATENCY;
    const bool persistentModes=std::getenv("CENTWEAVE_TEST_CLAP_PERSISTENT_MODES")!=nullptr;
    const bool freeRunningAttack=std::getenv("CENTWEAVE_TEST_CLAP_FREE_RUNNING_ATTACK")!=nullptr;
#ifdef _WIN32
    // SDL updates the Win32 environment, which loaded plug-ins may not see through their CRT.
    const bool expressionAudio=GetEnvironmentVariableW(L"CENTWEAVE_TEST_CLAP_EXPRESSION_AUDIO",nullptr,0)>0;
#else
    const bool expressionAudio=std::getenv("CENTWEAVE_TEST_CLAP_EXPRESSION_AUDIO")!=nullptr;
#endif
    std::uint64_t renderedFrames=0;
    bool omni=false,mono=false;
    std::array<bool,16> damper{},sostenuto{};
    double gain=1;
    std::array<double,CW_PARAMETER_COUNT> auxiliaryParameters=[] {std::array<double,CW_PARAMETER_COUNT> values{};values.fill(1);return values;}();
#ifdef CW_PROGRAM_BANK_TEST
    std::array<unsigned,16> bankMsb{},bankLsb{},selectedBank{};
#endif
#endif
#ifdef CW_NATIVE_GESTURE_TEST
    HWND nativeWindow=nullptr;
    static LRESULT CALLBACK nativeProc(HWND window,UINT message,WPARAM w,LPARAM l){
        if(message==WM_NCCREATE)SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW *>(l)->lpCreateParams));
        auto *s=reinterpret_cast<Instance *>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(s && message==WM_LBUTTONDOWN){const auto x=unsigned(LOWORD(l));s->nativeCommand(x<100?1u:x<200?2u:3u,x>=100 && x<200?double(x-100)/100:0);return 0;}
        return DefWindowProcW(window,message,w,l);
    }
    struct Command {unsigned id;double value;};std::array<Command,8> nativeCommands{};
    std::atomic<unsigned> nativeWrite{0},nativeRead{0};std::atomic<bool> nativeFault{false};
    void nativeCommand(unsigned id,double value){const auto w=nativeWrite.load();const auto n=(w+1)%nativeCommands.size();if(n==nativeRead.load(std::memory_order_acquire)){nativeFault=true;return;}nativeCommands[w]={id,value};nativeWrite.store(unsigned(n),std::memory_order_release);host->request_callback(host);}
    void nativeFlush(const clap_output_events_t *out){
        const auto *check=static_cast<const clap_host_thread_check_t*>(host->get_extension(host,CLAP_EXT_THREAD_CHECK));
        if(!check || !check->is_audio_thread(host)){nativeFault=true;return;}
        auto r=nativeRead.load();const auto w=nativeWrite.load(std::memory_order_acquire);
        while(r!=w){const auto command=nativeCommands[r];bool accepted=false;
            if(command.id==2){clap_event_param_value_t e{};e.header={sizeof(e),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,0};e.param_id=0;e.note_id=e.port_index=e.channel=e.key=-1;e.value=command.value;accepted=out->try_push(out,&e.header);gain=command.value;}
            else{clap_event_param_gesture_t e{};e.header={sizeof(e),0,CLAP_CORE_EVENT_SPACE_ID,static_cast<uint16_t>(command.id==1?CLAP_EVENT_PARAM_GESTURE_BEGIN:CLAP_EVENT_PARAM_GESTURE_END),0};e.param_id=0;accepted=out->try_push(out,&e.header);}
            if(!accepted)nativeFault=true;r=unsigned((r+1)%nativeCommands.size());
        }nativeRead.store(r,std::memory_order_release);
    }
#endif
    unsigned releaseSamples() const noexcept {
#ifdef CW_PROGRAM_MULTIBUS_TEST
        if(recordingTailChanges)return recordingRelease.load(std::memory_order_relaxed);
#endif
#ifdef CW_METADATA_RESCAN_TEST
        if(const auto samples=dynamicTail.load(std::memory_order_relaxed))return samples;
#endif
        return releaseLength;
    }
    static Instance &self(const clap_plugin_t *p){return *static_cast<Instance *>(p->plugin_data);}
    explicit Instance(const clap_host_t *h):host(h){
        if(nativeOnly)values.fill(1);
#ifdef CW_OUTPUT_CONFIGURATION_TEST
        // Unlike the CC tests, a newly loaded layout must sound without CC7.
        values.fill(1);
#endif
#ifdef CW_PROGRAM_VOICES_TEST
        if(persistentModes)values.fill(1);
#endif
        plugin={&descriptor,this,init,destroy,activate,deactivate,start,stop,reset,process,extension,tick};
    }
    static bool CLAP_ABI init(const clap_plugin_t*){return true;}
    static void CLAP_ABI destroy(const clap_plugin_t *p){
#ifdef CW_PROGRAM_MULTIBUS_TEST
        auto *host=self(p).host;
        loopPrerollHost.compare_exchange_strong(host,nullptr);
#endif
        delete &self(p);
    }
    static bool CLAP_ABI activate(const clap_plugin_t *p,double rate,uint32_t,uint32_t){
#ifdef CW_PROGRAM_VOICES_TEST
        if(!std::isfinite(rate) || rate<=0)return false;self(p).rate=rate;
#ifdef CW_PROGRAM_INPUT_FAILURE_TEST
        auto &s=self(p);s.activeLatency=s.programs[2]==125./127?CW_PROGRAM_VOICE_LATENCY*2:CW_PROGRAM_VOICE_LATENCY;
        s.delay={};s.cursor=0;
#endif
#endif
        return true;
    }
    static void CLAP_ABI deactivate(const clap_plugin_t*){}
    static bool CLAP_ABI start(const clap_plugin_t*){return true;}
    static void CLAP_ABI stop(const clap_plugin_t*){}
    static void CLAP_ABI reset(const clap_plugin_t *p){auto &s=self(p);s.voices={};
#ifdef CW_PROGRAM_VOICES_TEST
        s.damper={};s.sostenuto={};s.delay={};s.cursor=0;s.omni=s.mono=false;
#endif
    }
    static void CLAP_ABI tick(const clap_plugin_t *p){
#ifdef CW_NATIVE_GESTURE_TEST
        auto &native=self(p);const auto *check=static_cast<const clap_host_thread_check_t*>(native.host->get_extension(native.host,CLAP_EXT_THREAD_CHECK));
        if(!check || !check->is_main_thread(native.host))native.nativeFault=true;
        if(native.nativeWrite.load(std::memory_order_acquire)!=native.nativeRead.load())if(auto *params=static_cast<const clap_host_params_t*>(native.host->get_extension(native.host,CLAP_EXT_PARAMS)))params->request_flush(native.host);
#endif
#ifdef CW_METADATA_RESCAN_TEST
        auto &s=self(p);
        if(const auto request=s.presentationPending.exchange(0)){
            const unsigned flags=request==101 || request==106?CLAP_PARAM_RESCAN_INFO:request==102?CLAP_PARAM_RESCAN_TEXT:request==103?(CLAP_PARAM_RESCAN_INFO|CLAP_PARAM_RESCAN_TEXT):request==104?CLAP_PARAM_RESCAN_VALUES:(CLAP_PARAM_RESCAN_INFO|CLAP_PARAM_RESCAN_VALUES);
            if(flags&CLAP_PARAM_RESCAN_INFO)s.presentationInfo.store(request==106?2:1);
            if(auto *params=static_cast<const clap_host_params_t*>(s.host->get_extension(s.host,CLAP_EXT_PARAMS)))params->rescan(s.host,flags);
            if(auto *state=static_cast<const clap_host_state_t*>(s.host->get_extension(s.host,CLAP_EXT_STATE)))state->mark_dirty(s.host); // Callback acknowledgement, no fake parameter edits.
        }
        if(s.metadataPending.exchange(false)){
            s.metadataChanged.store(true);
#ifdef CW_METADATA_REACTIVATE_TEST
            s.host->request_restart(s.host);
#else
            if(auto *params=static_cast<const clap_host_params_t*>(s.host->get_extension(s.host,CLAP_EXT_PARAMS)))params->rescan(s.host,CLAP_PARAM_RESCAN_INFO);
#endif
        }
#endif
#ifdef CW_PROGRAM_CALLBACK_TEST
        ++callbacks;if(processingActive.load())++concurrentCallbacks;
        const auto *host=self(p).host;
        if(restartNextCallback.exchange(false)){
            restartCallbackOwner.store(p);
            host->request_restart(host);
        }
        if(restartCallbackOwner.load()==p && rescanFromRestartCallbackOwner.exchange(false)){
            const auto *params=static_cast<const clap_host_params_t *>(host->get_extension(host,CLAP_EXT_PARAMS));
            params->rescan(host,CLAP_PARAM_RESCAN_VALUES);
        }
#endif
    }
#ifdef CW_PROGRAM_VOICES_TEST
    // Test-only SDK feedback flood, requested by a deliberately distinctive
    // normalized Gain value. State loads never trigger it.
    static void feedbackFlood(Instance &s,double value,const clap_output_events_t *out){
        if(value!=.987654321 || !out)return;
        clap_event_param_value_t event{};event.header={sizeof(event),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,0};event.param_id=0;event.note_id=-1;event.port_index=event.channel=event.key=-1;
        for(unsigned i=0;i<1024;++i){event.value=.25+double(i%64)/128;s.gain=event.value;out->try_push(out,&event.header);}
    }
#endif
    static clap_process_status CLAP_ABI process(const clap_plugin_t *p,const clap_process_t *data){
#ifdef CW_PROGRAM_MULTIBUS_TEST
        if(data->transport && (data->transport->flags&CLAP_TRANSPORT_IS_LOOP_ACTIVE) &&
           data->transport->song_pos_beats<data->transport->loop_start_beats)
            loopPrerollHost.store(self(p).host);
        if(data->transport && data->transport->tsig_num==13 &&
           (data->transport->flags&CLAP_TRANSPORT_IS_LOOP_ACTIVE) &&
           data->transport->song_pos_beats>=data->transport->loop_end_beats)
            return CLAP_PROCESS_ERROR;
#endif
        const auto outputCount=self(p).outputs;
        if(data->audio_outputs_count!=outputCount)return CLAP_PROCESS_ERROR;
#ifdef CW_OUTPUT_CONFIGURATION_TEST
        for(unsigned bus=1;bus<outputCount;++bus){
            if(data->audio_outputs[bus].channel_count!=2)return CLAP_PROCESS_ERROR;
            for(unsigned c=0;c<2;++c)std::fill_n(data->audio_outputs[bus].data32[c],data->frames_count,0.f);
        }
#endif
        for(unsigned b=0;b<outputCount;++b)if(data->audio_outputs[b].channel_count!=2)return CLAP_PROCESS_ERROR;
        auto &s=self(p);uint32_t at=0;
#ifdef CW_NATIVE_GESTURE_TEST
        if(s.nativeFault.load())return CLAP_PROCESS_ERROR;
#endif
#ifdef CW_PROGRAM_CALLBACK_TEST
        // Deliberately slow only this test fixture, so owner-thread callback
        // servicing can be observed during (not merely after) DSP replay.
        struct Processing {bool active;explicit Processing(bool a):active(a){if(active){++processingActive;++processingCalls;}}~Processing(){if(active)--processingActive;}} processing(data->frames_count>1);
        if(processing.active){s.host->request_callback(s.host);std::this_thread::sleep_for(std::chrono::milliseconds(3));}
#endif
        for(uint32_t frame=0;frame<data->frames_count;++frame){
            while(at<data->in_events->size(data->in_events)){
                const auto *h=data->in_events->get(data->in_events,at);if(h->time!=frame)break;++at;
#ifdef CW_PROGRAM_VOICES_TEST
                if(h->type==CLAP_EVENT_PARAM_VALUE && h->size==sizeof(clap_event_param_value_t)){
                    const auto &e=*reinterpret_cast<const clap_event_param_value_t *>(h);
                    if(e.param_id>=CW_PARAMETER_COUNT || !std::isfinite(e.value) || e.value<0 || e.value>1)return CLAP_PROCESS_ERROR;if(e.param_id){s.auxiliaryParameters[e.param_id]=e.value;
#ifdef CW_NATIVE_GESTURE_TEST
                        s.nativeCommand(e.param_id,e.value);
#endif
                    }else{s.gain=e.value;feedbackFlood(s,e.value,data->out_events);}
#ifdef CW_METADATA_RESCAN_TEST
                    if(!s.metadataRequested.exchange(true)){s.metadataPending.store(true);s.host->request_callback(s.host);
                        if(auto *tail=static_cast<const clap_host_tail_t*>(s.host->get_extension(s.host,CLAP_EXT_TAIL)))tail->changed(s.host);}
#endif
                }else
#endif
                if(h->type==CLAP_EVENT_MIDI_SYSEX && h->size==sizeof(clap_event_midi_sysex_t)){
                    const auto &e=*reinterpret_cast<const clap_event_midi_sysex_t*>(h);
                    if(e.port_index!=1 || !e.buffer || e.size<3 || e.size>16384 || e.buffer[0]!=0xf0 || e.buffer[e.size-1]!=0xf7)return CLAP_PROCESS_ERROR;
                    unsigned sum=0;for(unsigned i=1;i+1<e.size;++i){if(e.buffer[i]>=128)return CLAP_PROCESS_ERROR;sum=(sum*33+e.buffer[i])&16383;}
#ifdef CW_SYSEX_STATE_TEST
                    // Observe ordering across message kinds, not merely among SysEx.
                    sum=(sum+unsigned(std::lround(s.values[2]*127))*13+unsigned(std::lround(s.programs[2]*127))*37)&16383;
#endif
                    s.sysexAccumulator=(s.sysexAccumulator*17+sum)&16383;
                    s.sysexSignal=double(s.sysexAccumulator)/16384*.05;
                }else if(h->type==CLAP_EVENT_MIDI && h->size==sizeof(clap_event_midi_t)){
                    const auto &event=*reinterpret_cast<const clap_event_midi_t *>(h);
                    if(event.port_index!=1 || event.data[1]>127 || event.data[2]>127)return CLAP_PROCESS_ERROR;
                    if((event.data[0]&240)==192){if(event.data[2]!=0)return CLAP_PROCESS_ERROR;
#ifdef CW_PROGRAM_INPUT_FAILURE_TEST
                        if(event.data[1]==126)return CLAP_PROCESS_ERROR;
#endif
                        const auto channel=event.data[0]&15;s.programs[channel]=double(event.data[1])/127;
#ifdef CW_PROGRAM_INPUT_FAILURE_TEST
                        if(channel==2 && ((event.data[1]==125)!=(s.activeLatency>CW_PROGRAM_VOICE_LATENCY)))s.host->request_restart(s.host);
#endif
#ifdef CW_PROGRAM_PARAMETER_RESET_TEST
                        s.gain=1;
#endif
#ifdef CW_PROGRAM_BANK_TEST
                        s.selectedBank[channel]=s.bankMsb[channel]*128+s.bankLsb[channel];
#endif
                    }
                    else if((event.data[0]&240)==176){
                        const unsigned channel=event.data[0]&15,cc=event.data[1],value=event.data[2];
                        if(cc==7)s.values[channel]=double(value)/127;
#ifdef CW_PROGRAM_CALLBACK_TEST
                        if(cc==1 && channel==2 && value==110 && data->transport &&
                           (data->transport->flags&CLAP_TRANSPORT_IS_LOOP_ACTIVE))s.host->request_restart(s.host);
#endif
#ifdef CW_METADATA_RESCAN_TEST
                        if(cc==1 && channel==2 && value>=101 && value<=106){s.presentationPending.store(value);s.host->request_callback(s.host);}
                        if(cc==1 && channel==2 && value==107)s.updateTail(192);
                        if(cc==1 && channel==2 && value==108)s.extendTailOnRelease=true;
                        if(cc==64 && channel==2 && value<64 && s.extendTailOnRelease &&
                           std::ranges::any_of(s.voices,[](const auto &voice){return voice.id>=0 && voice.channel==2 && !voice.keyDown;})){
                            s.extendTailOnRelease=false;
                            s.updateTail(704);
                        }
#endif
#ifdef CW_PROGRAM_BANK_TEST
                        if(cc==0)s.bankMsb[channel]=value;if(cc==32)s.bankLsb[channel]=value;
#endif
#ifdef CW_INCREMENTAL_CC_TEST
                        if(cc==96)s.values[channel]=std::min(1.,s.values[channel]+1./127);
                        if(cc==97)s.values[channel]=std::max(0.,s.values[channel]-1./127);
#endif
#ifdef CW_PROGRAM_VOICES_TEST
                        if(cc==120 && !s.nativeReleaseOnly)
                            for(auto &v:s.voices)if(v.id>=0 && v.channel==int(channel))v={};
                        if(cc>=123 && (cc!=123 || !s.nativeReleaseOnly))for(auto &v:s.voices)if(v.id>=0 && v.channel==int(channel)){
                            v.keyDown=false;if(!s.damper[channel] && !v.sostenuto && !v.release)v.release=s.releaseSamples();
                        }
                        if(s.persistentModes && channel==2 && cc>=124){
                            // Test receiver's basic channel is 2. Subsequent
                            // Note On acceptance and voice allocation depend on mode.
                            if(cc==124 || cc==125)s.omni=cc==125;
                            if(cc==126 || cc==127)s.mono=cc==126 && value==1;
                        }
#ifdef CW_PROGRAM_MULTIBUS_TEST
                        if(s.recordingTailChanges && cc==64 && s.damper[channel] && value<64 &&
                           std::ranges::any_of(s.voices,[&](const auto &voice){
                               return voice.id>=0 && voice.channel==int(channel) && !voice.keyDown;
                           })){
                            s.recordingRelease.store(704,std::memory_order_relaxed);
                            if(auto *tail=static_cast<const clap_host_tail_t *>(s.host->get_extension(s.host,CLAP_EXT_TAIL)))
                                tail->changed(s.host);
                        }
#endif
                        if(cc==64)s.damper[channel]=value>=64;
                        if(cc==66){
                            const bool was=s.sostenuto[channel];s.sostenuto[channel]=value>=64;
                            for(auto &v:s.voices)if(v.id>=0 && v.channel==int(channel)){
                                if(value<64)v.sostenuto=false;else if(!was && v.keyDown)v.sostenuto=true;
                            }
                        }
                        if(cc==121){s.damper[channel]=s.sostenuto[channel]=false;for(auto &v:s.voices)if(v.id>=0 && v.channel==int(channel))v.sostenuto=false;}
                        if(cc==64 || cc==66 || cc==121)for(auto &v:s.voices)if(v.id>=0 && v.channel==int(channel) && !v.keyDown && !s.damper[channel] && !v.sostenuto && !v.release)v.release=s.releaseSamples();
#endif
                    }
                    else return CLAP_PROCESS_ERROR;
                }else if(h->type==CLAP_EVENT_NOTE_CHOKE && h->size==sizeof(clap_event_note_t)){
                    const auto &event=*reinterpret_cast<const clap_event_note_t *>(h);
                    if(event.port_index!=1 || event.channel<0 || event.channel>15)return CLAP_PROCESS_ERROR;
                    for(auto &voice:s.voices)if(voice.id>=0 && voice.channel==event.channel &&
                        (event.key<0 || voice.key==event.key) && (event.note_id<0 || voice.id==event.note_id))voice={};
                }else if((h->type==CLAP_EVENT_NOTE_ON || h->type==CLAP_EVENT_NOTE_OFF) && h->size==sizeof(clap_event_note_t)){
                    const auto &event=*reinterpret_cast<const clap_event_note_t *>(h);
                    if(event.port_index!=1 || event.channel<0 || event.channel>15)return CLAP_PROCESS_ERROR;
                    if(h->type==CLAP_EVENT_NOTE_ON){
#ifdef CW_PROGRAM_VOICES_TEST
                        if(s.persistentModes){
                            if(!s.omni && event.channel!=2)continue;
                            if(s.mono)for(auto &voice:s.voices)
                                if(voice.id>=0 && (s.omni || voice.channel==event.channel))voice={};
                        }
#endif
                        auto free=std::find_if(s.voices.begin(),s.voices.end(),[](const auto &v){return v.id<0;});if(free==s.voices.end())return CLAP_PROCESS_ERROR;
                        *free={event.note_id,event.channel,event.key,event.velocity};
#ifdef CW_PROGRAM_VOICES_TEST
                        free->hz=440*std::exp2((event.key-69)/12.);
                        // Expose attack-time CC ordering independently of later
                        // gain changes. Full volume starts at phase zero.
                        free->phase=2*3.14159265358979323846*(1-s.values[event.channel]*s.gain);
                        if(s.freeRunningAttack)
                            free->phase+=2*3.14159265358979323846*double(s.renderedFrames%257)/257;
#endif
                    }else{
                        auto found=std::find_if(s.voices.begin(),s.voices.end(),[&](const auto &v){return v.id==event.note_id && v.channel==event.channel && v.key==event.key;});
                        if(found==s.voices.end()){
#ifdef CW_PROGRAM_VOICES_TEST
                            if(s.persistentModes)continue;
#endif
                            return CLAP_PROCESS_ERROR;
                        }
#ifdef CW_PROGRAM_VOICES_TEST
                        found->keyDown=false;
                        if(!s.damper[event.channel] && !found->sostenuto && !found->release)found->release=s.releaseSamples();
#else
                        *found={};
#endif
                    }
                }else if(h->type==CLAP_EVENT_NOTE_EXPRESSION && h->size==sizeof(clap_event_note_expression_t)){
                    const auto &event=*reinterpret_cast<const clap_event_note_expression_t *>(h);
                    if(event.port_index!=1)return CLAP_PROCESS_ERROR;
                    const auto target=std::find_if(s.voices.begin(),s.voices.end(),[&](const auto &v){return v.id==event.note_id && v.channel==event.channel && v.key==event.key;});
                    if(target==s.voices.end()){
#ifdef CW_PROGRAM_VOICES_TEST
                        if(s.persistentModes)continue;
#endif
                        return CLAP_PROCESS_ERROR;
                    }
#ifdef CW_PROGRAM_VOICES_TEST
                    if(event.expression_id==CLAP_NOTE_EXPRESSION_TUNING)target->hz=440*std::exp2((target->key-69+event.value)/12.);
                    if(s.expressionAudio){
                        if(event.expression_id==CLAP_NOTE_EXPRESSION_PRESSURE)target->pressureGain=.5+.5*event.value;
                        if(event.expression_id==CLAP_NOTE_EXPRESSION_BRIGHTNESS)target->brightnessGain=.5+.5*event.value;
                    }
#endif
                }else return CLAP_PROCESS_ERROR;
            }
            double noteValue=0;for(const auto &voice:s.voices)if(voice.id>=0)noteValue+=s.values[voice.channel]*voice.velocity*(voice.channel==2?.01:voice.channel==11?.02:.04);
            double programValue=0;for(unsigned c=0;c<16;++c)programValue+=s.programs[c]*.001*(c+1);
#ifdef CW_PROGRAM_VOICES_TEST
            double generated=0;
            for(auto &voice:s.voices)if(voice.id>=0){
                double bankGain=1;
#ifdef CW_PROGRAM_BANK_TEST
                bankGain+=.01*s.selectedBank[voice.channel];
#endif
                // An infinite tail can resume after a silent interval.
                if(!s.releaseGap || voice.release<4900 || voice.release>9950)
                    generated+=std::sin(voice.phase)*.02*s.values[voice.channel]*s.gain*voice.velocity*(1+2*s.programs[voice.channel])*bankGain*(voice.release?double(voice.release)/s.releaseSamples():1)*voice.pressureGain*voice.brightnessGain;
                voice.phase+=2*3.14159265358979323846*voice.hz/s.rate;
                if(voice.release && !--voice.release)voice={};
            }
#ifdef CW_NATIVE_GESTURE_TEST
            generated+=.0123*s.gain; // Idle editor output must never leak into the arrangement.
#endif
#ifdef CW_MODE_AUDIT_TEST
            generated*=s.offlineAudit?2:1;
#endif
            const float value=s.delay[s.cursor];s.delay[s.cursor]=float(generated);s.cursor=(s.cursor+1)%s.activeLatency;
            if(s.freeRunningAttack)++s.renderedFrames;
#else
            const float value=float(s.values[2]*.1+s.values[11]*.2+programValue+noteValue);
#endif
#ifdef CW_OUTPUT_CONFIGURATION_TEST
            // Exercise the restored aux route on the 17-port layout and the
            // main route on stereo. Only a real note produces a signal.
            for(unsigned c=0;c<2;++c)data->audio_outputs[outputCount-1].data32[c][frame]=value;
#else
            for(unsigned c=0;c<2;++c)data->audio_outputs[0].data32[c][frame]=value+float(s.sysexSignal);
#endif
#ifdef CW_PROGRAM_MULTIBUS_TEST
            const bool looping=data->transport && (data->transport->flags&CLAP_TRANSPORT_IS_LOOP_ACTIVE);
            data->audio_outputs[1].data32[0][frame]=(looping?.75f:.5f)*value;
            data->audio_outputs[1].data32[1][frame]=(looping?-.125f:-.25f)*value;
#endif
        }
        return CLAP_PROCESS_CONTINUE;
    }
    static const void *CLAP_ABI extension(const clap_plugin_t*,const char *id){
#ifdef CW_NATIVE_GESTURE_TEST
        static const clap_plugin_gui_t gui={
            [](const clap_plugin_t *,const char *api,bool floating)->bool{return api && !std::strcmp(api,CLAP_WINDOW_API_WIN32) && !floating;},
            [](const clap_plugin_t *,const char **api,bool *floating)->bool{*api=CLAP_WINDOW_API_WIN32;*floating=false;return true;},
            [](const clap_plugin_t *,const char *api,bool floating)->bool{return api && !std::strcmp(api,CLAP_WINDOW_API_WIN32) && !floating;},
            [](const clap_plugin_t *p){auto &s=self(p);if(s.nativeWindow)DestroyWindow(s.nativeWindow);s.nativeWindow=nullptr;},
            [](const clap_plugin_t *,double)->bool{return true;},
            [](const clap_plugin_t *,uint32_t *w,uint32_t *h)->bool{*w=640;*h=320;return true;},
            [](const clap_plugin_t *)->bool{return false;},
            [](const clap_plugin_t *,clap_gui_resize_hints_t *)->bool{return false;},
            [](const clap_plugin_t *,uint32_t *w,uint32_t *h)->bool{*w=640;*h=320;return true;},
            [](const clap_plugin_t *,uint32_t w,uint32_t h)->bool{return w==640 && h==320;},
            [](const clap_plugin_t *p,const clap_window_t *parent)->bool{if(!parent || std::strcmp(parent->api,CLAP_WINDOW_API_WIN32))return false;auto &s=self(p);WNDCLASSW cls{};cls.lpfnWndProc=nativeProc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"CentweaveNativeGestureFixture";RegisterClassW(&cls);s.nativeWindow=CreateWindowExW(0,cls.lpszClassName,L"Centweave native gesture fixture",WS_CHILD|WS_VISIBLE,0,0,640,320,static_cast<HWND>(parent->win32),nullptr,cls.hInstance,&s);return s.nativeWindow!=nullptr;},
            [](const clap_plugin_t *,const clap_window_t *)->bool{return false;},
            [](const clap_plugin_t *,const char *){},
            [](const clap_plugin_t *p)->bool{auto w=self(p).nativeWindow;if(w)ShowWindow(w,SW_SHOW);return w!=nullptr;},
            [](const clap_plugin_t *p)->bool{auto w=self(p).nativeWindow;if(w)ShowWindow(w,SW_HIDE);return w!=nullptr;}
        };
        if(!std::strcmp(id,CLAP_EXT_GUI))return &gui;
#endif

#ifdef CW_MODE_AUDIT_TEST
        static const clap_plugin_render_t render={
            [](const clap_plugin_t*)->bool{
#ifdef CW_HARD_REALTIME_TEST
                return true;
#else
                return false;
#endif
            },
            [](const clap_plugin_t *p,clap_plugin_render_mode mode)->bool{
                if(mode!=CLAP_RENDER_REALTIME && mode!=CLAP_RENDER_OFFLINE)return false;
#ifdef CW_HARD_REALTIME_TEST
                if(mode!=CLAP_RENDER_REALTIME)return false;
#endif
                self(p).offlineAudit=mode==CLAP_RENDER_OFFLINE;return true;
            }};
        if(!std::strcmp(id,CLAP_EXT_RENDER))return &render;
#endif
#ifdef CW_PROGRAM_VOICES_TEST
        static const clap_plugin_tail_t tail={[](const clap_plugin_t *source)->uint32_t{
#ifdef CW_PROGRAM_MULTIBUS_TEST
            if(const auto &s=self(source);s.recordingTailChanges)return s.recordingRelease.load(std::memory_order_relaxed);
            if(self(source).combinedRecordingTail)return self(source).releaseLength;
#endif
            if(const auto *mode=std::getenv("CENTWEAVE_TEST_RECORDING_TAIL");mode && !std::strcmp(mode,"infinite"))
                return 0x7fffffffu;
#ifdef CW_METADATA_RESCAN_TEST
            const auto &s=self(source);
            if(const auto samples=s.dynamicTail.load(std::memory_order_relaxed)){
                const auto *threads=static_cast<const clap_host_thread_check_t *>(
                    s.host->get_extension(s.host,CLAP_EXT_THREAD_CHECK));
                if(!threads || (!threads->is_audio_thread(s.host) && !threads->is_main_thread(s.host)))return 0;
                return samples;
            }
            return s.metadataRequested.load()?128u:64u;
#else
            (void)source;return 64;
#endif
        }};
        static const clap_plugin_latency_t latency={[](const clap_plugin_t *p)->uint32_t{return self(p).activeLatency;}};
        if(!std::strcmp(id,CLAP_EXT_TAIL)){
            const auto *mode=std::getenv("CENTWEAVE_TEST_RECORDING_TAIL");
            return mode && !std::strcmp(mode,"unknown")?nullptr:&tail;
        }
        if(!std::strcmp(id,CLAP_EXT_LATENCY))return &latency;
        static const clap_plugin_params_t params={
            [](const clap_plugin_t*)->uint32_t{return CW_PARAMETER_COUNT;},
            [](const clap_plugin_t *source,uint32_t i,clap_param_info_t *p)->bool{if(i>=CW_PARAMETER_COUNT)return false;*p={};p->id=i;p->flags=CLAP_PARAM_IS_AUTOMATABLE;
#ifdef CW_NATIVE_GESTURE_TEST
                if(i)p->flags|=CLAP_PARAM_IS_HIDDEN|CLAP_PARAM_REQUIRES_PROCESS;
#endif
#ifdef CW_HIDDEN_PARAMETER_TEST
                p->flags|=CLAP_PARAM_IS_HIDDEN;
#endif

#ifdef CW_METADATA_RESCAN_TEST
                const auto presentation=self(source).presentationInfo.load();
                std::strcpy(p->name,presentation==2?"Restored gain":presentation==1?"Presented gain":self(source).metadataChanged.load()?"Refreshed gain":"Gain");
                if(presentation==1)p->flags|=CLAP_PARAM_IS_HIDDEN;
#else
                (void)source;std::strcpy(p->name,i?"Auxiliary parameter":"Gain");
#endif
                p->min_value=0;p->max_value=1;p->default_value=1;return true;},
            [](const clap_plugin_t *p,clap_id i,double *v)->bool{if(i>=CW_PARAMETER_COUNT)return false;*v=i?self(p).auxiliaryParameters[i]:self(p).gain;return true;},
            [](const clap_plugin_t*,clap_id,double,char*,uint32_t)->bool{return false;},
            [](const clap_plugin_t*,clap_id,const char*,double*)->bool{return false;},
            [](const clap_plugin_t *p,const clap_input_events_t *in,const clap_output_events_t *out){for(uint32_t i=0;i<in->size(in);++i){const auto *h=in->get(in,i);if(h->type==CLAP_EVENT_PARAM_VALUE && h->size==sizeof(clap_event_param_value_t)){const auto &e=*reinterpret_cast<const clap_event_param_value_t *>(h);if(e.param_id<CW_PARAMETER_COUNT && std::isfinite(e.value) && e.value>=0 && e.value<=1){if(e.param_id)self(p).auxiliaryParameters[e.param_id]=e.value;else{self(p).gain=e.value;feedbackFlood(self(p),e.value,out);}}}}}};
#ifdef CW_NATIVE_GESTURE_TEST
        static auto nativeParams=params;
        nativeParams.flush=[](const clap_plugin_t *p,const clap_input_events_t *in,const clap_output_events_t *out){params.flush(p,in,out);self(p).nativeFlush(out);};
        if(!std::strcmp(id,CLAP_EXT_PARAMS))return &nativeParams;
#else
        if(!std::strcmp(id,CLAP_EXT_PARAMS))return &params;
#endif
#endif
        static const clap_plugin_note_ports_t notes={
            [](const clap_plugin_t*,bool input)->uint32_t{return input?2:0;},
            [](const clap_plugin_t *p,uint32_t index,bool input,clap_note_port_info_t *info)->bool{
                if(!input || index>1)return false;*info={};info->id=index;std::strcpy(info->name,index?"CC input":"Unsupported input");
                info->supported_dialects=index?CLAP_NOTE_DIALECT_CLAP:CLAP_NOTE_DIALECT_MIDI2;
                if(index && !self(p).nativeOnly)info->supported_dialects|=CLAP_NOTE_DIALECT_MIDI;
                info->preferred_dialect=index?CLAP_NOTE_DIALECT_CLAP:CLAP_NOTE_DIALECT_MIDI2;return true;
            }};
#ifdef CW_OUTPUT_CONFIGURATION_TEST
        static const clap_plugin_audio_ports_config_t configs={
            [](const clap_plugin_t*)->uint32_t{return 2;},
            [](const clap_plugin_t*,uint32_t n,clap_audio_ports_config_t *info)->bool{
                if(n>=2)return false;
                *info={};info->id=n?17:1;
                std::strcpy(info->name,n?"Separate outputs":"Stereo");
                info->output_port_count=info->id;
                info->has_main_output=true;
                info->main_output_channel_count=2;
                info->main_output_port_type=CLAP_PORT_STEREO;
                return true;
            },
            [](const clap_plugin_t *p,clap_id id)->bool{
                if(id!=1 && id!=17)return false;
                self(p).outputs=id;
                return true;
            }};
        if(!std::strcmp(id,CLAP_EXT_AUDIO_PORTS_CONFIG))return &configs;
#endif
        static const clap_plugin_audio_ports_t audio={
            [](const clap_plugin_t *p,bool input)->uint32_t{return input?0:self(p).outputs;},
            [](const clap_plugin_t *p,uint32_t index,bool input,clap_audio_port_info_t *info)->bool{
                if(input || index>=self(p).outputs)return false;*info={};info->id=index;std::strcpy(info->name,index?"Aux":"Main");info->flags=index?0:CLAP_AUDIO_PORT_IS_MAIN;info->channel_count=2;info->port_type=CLAP_PORT_STEREO;info->in_place_pair=CLAP_INVALID_ID;return true;
            }};
        static const clap_plugin_state_t state={
#ifdef CW_PROGRAM_BANK_TEST
            [](const clap_plugin_t *p,const clap_ostream_t *out)->bool{auto &s=self(p);std::array<double,81> v{};std::copy(s.values.begin(),s.values.end(),v.begin());std::copy(s.programs.begin(),s.programs.end(),v.begin()+16);v[32]=s.gain;for(unsigned i=0;i<16;++i){v[33+i]=s.bankMsb[i];v[49+i]=s.bankLsb[i];v[65+i]=s.selectedBank[i];}return out->write(out,v.data(),sizeof(v))==sizeof(v);},
            [](const clap_plugin_t *p,const clap_istream_t *in)->bool{auto &s=self(p);std::array<double,81> v{};if(in->read(in,v.data(),sizeof(v))!=sizeof(v))return false;for(unsigned i=0;i<v.size();++i)if(!std::isfinite(v[i]) || v[i]<0 || v[i]>(i<33?1:i<65?127:16383))return false;std::copy_n(v.begin(),16,s.values.begin());std::copy_n(v.begin()+16,16,s.programs.begin());s.gain=v[32];for(unsigned i=0;i<16;++i){s.bankMsb[i]=unsigned(v[33+i]);s.bankLsb[i]=unsigned(v[49+i]);s.selectedBank[i]=unsigned(v[65+i]);}return true;}};
#elif defined(CW_SYSEX_STATE_TEST)
            [](const clap_plugin_t *p,const clap_ostream_t *out)->bool{std::array<double,33> v{};std::copy(self(p).values.begin(),self(p).values.end(),v.begin());std::copy(self(p).programs.begin(),self(p).programs.end(),v.begin()+16);v[32]=self(p).sysexAccumulator/16384.;return out->write(out,v.data(),sizeof(v))==sizeof(v);},
            [](const clap_plugin_t *p,const clap_istream_t *in)->bool{std::array<double,33> v{};if(in->read(in,v.data(),sizeof(v))!=sizeof(v))return false;for(double value:v)if(!std::isfinite(value) || value<0 || value>1)return false;if(v[32]>=1)return false;std::copy_n(v.begin(),16,self(p).values.begin());std::copy_n(v.begin()+16,16,self(p).programs.begin());self(p).sysexAccumulator=unsigned(std::lround(v[32]*16384));self(p).sysexSignal=self(p).sysexAccumulator/16384.*.05;return true;}};
#elif defined(CW_PROGRAM_VOICES_TEST)
            [](const clap_plugin_t *p,const clap_ostream_t *out)->bool{std::array<double,33> v{};std::copy(self(p).values.begin(),self(p).values.end(),v.begin());std::copy(self(p).programs.begin(),self(p).programs.end(),v.begin()+16);v[32]=self(p).gain;return out->write(out,v.data(),sizeof(v))==sizeof(v);},
            [](const clap_plugin_t *p,const clap_istream_t *in)->bool{std::array<double,33> v{};if(in->read(in,v.data(),sizeof(v))!=sizeof(v))return false;for(double value:v)if(!std::isfinite(value) || value<0 || value>1)return false;std::copy_n(v.begin(),16,self(p).values.begin());std::copy_n(v.begin()+16,16,self(p).programs.begin());self(p).gain=v[32];return true;}};
#else
            [](const clap_plugin_t *p,const clap_ostream_t *out)->bool{std::array<double,32> v{};std::copy(self(p).values.begin(),self(p).values.end(),v.begin());std::copy(self(p).programs.begin(),self(p).programs.end(),v.begin()+16);return out->write(out,v.data(),sizeof(v))==sizeof(v);},
            [](const clap_plugin_t *p,const clap_istream_t *in)->bool{std::array<double,32> v{};if(in->read(in,v.data(),sizeof(v))!=sizeof(v))return false;for(double value:v)if(!std::isfinite(value) || value<0 || value>1)return false;std::copy_n(v.begin(),16,self(p).values.begin());std::copy_n(v.begin()+16,16,self(p).programs.begin());return true;}};
#endif
        if(!std::strcmp(id,CLAP_EXT_NOTE_PORTS))return &notes;
        if(!std::strcmp(id,CLAP_EXT_AUDIO_PORTS))return &audio;
        if(!std::strcmp(id,CLAP_EXT_STATE))return &state;
        return nullptr;
    }
};
const clap_plugin_factory_t factory={
    [](const clap_plugin_factory_t*)->uint32_t{return 1;},
    [](const clap_plugin_factory_t*,uint32_t index)->const clap_plugin_descriptor_t*{return index?nullptr:&descriptor;},
    [](const clap_plugin_factory_t*,const clap_host_t *host,const char *id)->const clap_plugin_t*{return std::strcmp(id,descriptor.id)?nullptr:&(new Instance(host))->plugin;}};
bool CLAP_ABI init(const char*){return true;}
void CLAP_ABI deinit(){}
const void *CLAP_ABI getFactory(const char *id){return std::strcmp(id,CLAP_PLUGIN_FACTORY_ID)?nullptr:&factory;}
}
extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry={CLAP_VERSION,init,deinit,getFactory};
#ifdef CW_PROGRAM_MULTIBUS_TEST
extern "C" CLAP_EXPORT bool cw_test_restart_loop_preroll(){
    const auto *host=loopPrerollHost.exchange(nullptr);
    if(!host)return false;
    host->request_restart(host);
    return true;
}
#endif
#ifdef CW_PROGRAM_CALLBACK_TEST
extern "C" CLAP_EXPORT unsigned cw_test_program_callbacks(unsigned action){
    if(action==3 && !processingActive.load()){
        callbacks=0;concurrentCallbacks=0;processingCalls=0;restartNextCallback=false;
        restartCallbackOwner=nullptr;rescanFromRestartCallbackOwner=false;
    }
    if(action==4)restartNextCallback=true;
    if(action==5){
        const auto *owner=restartCallbackOwner.load();
        if(!owner)return 0;
        rescanFromRestartCallbackOwner=true;
        const auto *host=Instance::self(owner).host;
        host->request_callback(host);
        return 1;
    }
    return action==0?callbacks.load():action==1?concurrentCallbacks.load():action==2?processingCalls.load():processingActive.load();
}
#endif
