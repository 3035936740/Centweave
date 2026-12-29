// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Deterministic protocol fixture, not a user-facing instrument.
#if defined(CW_WORKER_CRASH_TEST) || defined(CW_WORKER_HANG_TEST) || defined(CW_WORKER_GUI_TEST) || defined(CW_WORKER_MAIN_STALL_TEST) || (defined(CW_WORKER_MULTIINPUT_TEST) && defined(_WIN64))
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <atomic>
#include <thread>
#include <chrono>
#include <array>
#include <clap/clap.h>
#include <clap/ext/timer-support.h>
#include <cmath>
#include <cstring>
#include <numbers>
#ifdef CW_EDITOR_LIFECYCLE_TEST
#include "EditorLifecycleFixture.h"
#include <limits>
static unsigned parameterMetadataFault=0;
static std::array<unsigned,3> parameterMetadataCalls{};
extern "C" CLAP_EXPORT unsigned cw_test_parameter_metadata(unsigned fault,unsigned query){
    if(!query){parameterMetadataFault=fault;parameterMetadataCalls={};return 0;}
    return query<=3?parameterMetadataCalls[query-1]:0;
}
#endif
#if defined(CW_WORKER_MULTIINPUT_TEST) && defined(_WIN64)
#include <string>
// Only the isolated suspended-graph test arms this fixture. Bound both
// waits so a blocking owner fails the test instead of deadlocking it.
static bool stoppedCaptureGate(const wchar_t *phase){
    wchar_t name[96]{};
    const auto length=GetEnvironmentVariableW(L"CENTWEAVE_TEST_CLAP_CAPTURE_GATE",name,96);
    if(!length)return true;
    if(length>=96)return false;
    const auto entered=OpenEventW(EVENT_MODIFY_STATE,FALSE,(std::wstring(name)+phase).c_str());
    const auto release=OpenEventW(SYNCHRONIZE,FALSE,name);
    const bool ok=entered && release && SetEvent(entered) && WaitForSingleObject(release,3000)==WAIT_OBJECT_0;
    if(release)CloseHandle(release);
    if(entered)CloseHandle(entered);
    return ok;
}
#endif
static const clap_host_t *testHost = nullptr;
static std::atomic<unsigned> liveInstances{0},mainThreadDestructions{0},wrongThreadDestructions{0},wrongThreadStops{0};
static std::atomic<bool> renderGateArmed{false},renderGateEntered{false},renderGateReleased{true};
// Test-only deterministic in-process render stall. Inert unless explicitly
// armed; existing plugin classes and descriptors are unchanged.
extern "C" CLAP_EXPORT unsigned cw_test_render_gate(unsigned action){
    if(action==1){renderGateEntered.store(false);renderGateReleased.store(false);renderGateArmed.store(true);}
    if(action==2){renderGateReleased.store(true);renderGateArmed.store(false);}
    return renderGateEntered.load()?1u:0u;
}
// Arm one state save (1) or load (6), observe entry (2), release it (3) or fail it (4).
// A blocked host eventually receives an error instead of hanging the suite.
static std::atomic<unsigned> stateGate{0};
static bool waitForStateGate(unsigned armed){
    if(!stateGate.compare_exchange_strong(armed,2))return true;
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(stateGate.load()==2){
        if(std::chrono::steady_clock::now()>=until){stateGate.store(5);return false;}
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return stateGate.load()==3;
}
extern "C" CLAP_EXPORT unsigned cw_test_state_gate(unsigned action){
    if(action)stateGate.store(action);
    return stateGate.load();
}
extern "C" CLAP_EXPORT unsigned cw_test_lifecycle(unsigned index){
    return index==0?liveInstances.load():index==1?mainThreadDestructions.load():index==2?wrongThreadDestructions.load():wrongThreadStops.load();
}
static std::atomic<bool> processThreadValid{false};
#if defined(CW_WORKER_MULTIINPUT_TEST)
static unsigned renderPolicy = 536870912, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_INPUT_STATE_TEST)
static unsigned renderPolicy = 1073741824, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_LAYOUT_STATE_TEST)
static unsigned renderPolicy = 262144, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_EXPRESSION_STATE_TEST)
static unsigned renderPolicy = 512|134217728, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_NATIVE_PORT_TEST)
static unsigned renderPolicy = 16777216, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_MPE_PORT_TEST)
static unsigned renderPolicy = 16777216|131072, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_MPE_SOURCE_TEST)
static unsigned renderPolicy = 16777216|131072, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_DYNAMIC_MPE_SOURCE_TEST)
static unsigned renderPolicy = 134217728, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_TOUCH_TEST)
static unsigned renderPolicy = 32768, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_EDITS_TEST)
static unsigned renderPolicy = 8192, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_MULTIBUS_TEST)
static unsigned renderPolicy = 4194304, renderMode = CLAP_RENDER_REALTIME;
#else
static unsigned renderPolicy = 0, renderMode = CLAP_RENDER_REALTIME;
#endif
extern "C" CLAP_EXPORT unsigned cw_test_render(unsigned policy) {
    renderPolicy = policy;
    return renderMode;
}
extern "C" CLAP_EXPORT unsigned cw_test_threads() {
    auto *check = static_cast<const clap_host_thread_check_t *>(testHost->get_extension(testHost,CLAP_EXT_THREAD_CHECK));
    if (!check) return 0;
    return (check->is_main_thread(testHost) ? 1u : 0u) | (check->is_audio_thread(testHost) ? 2u : 0u) | (processThreadValid ? 4u : 0u);
}
extern "C" CLAP_EXPORT bool cw_test_audio_rescan(unsigned flag, bool notify) {
    if(!testHost)return false;
    auto *ports=static_cast<const clap_host_audio_ports_t *>(testHost->get_extension(testHost,CLAP_EXT_AUDIO_PORTS));
    if(!ports || !ports->is_rescan_flag_supported(testHost,flag))return false;
    if(notify)ports->rescan(testHost,flag);
    return true;
}
extern "C" CLAP_EXPORT unsigned cw_test_note_rescan(unsigned flags) {
    if(!testHost)return 0;
    auto *ports=static_cast<const clap_host_note_ports_t *>(testHost->get_extension(testHost,CLAP_EXT_NOTE_PORTS));
    if(!ports)return 0;
    if(flags)ports->rescan(testHost,flags);
    return ports->supported_dialects(testHost);
}
extern "C" CLAP_EXPORT bool cw_test_restart(bool latency) {
    if (!testHost) return false;
    if (latency) {
        auto *extension = static_cast<const clap_host_latency_t *>(testHost->get_extension(testHost, CLAP_EXT_LATENCY));
        if (!extension) return false;
        extension->changed(testHost);
    } else testHost->request_restart(testHost);
    return true;
}
static unsigned flushCount = 0;
static std::array<std::atomic<double>,4> observedTransport{};
extern "C" CLAP_EXPORT double cw_test_transport(unsigned i){return i<4?observedTransport[i].load(std::memory_order_relaxed):-1;}
static std::array<double,16> observedMpeHz{};
static std::array<double,16> observedBrightness{};
extern "C" CLAP_EXPORT double cw_test_brightness(unsigned index){return index<16?observedBrightness[index]:-1;}
static std::array<double,16> observedPressure{};
extern "C" CLAP_EXPORT double cw_test_pressure(unsigned index){return index<16?observedPressure[index]:-1;}
static unsigned mpeZoneCount=0;
extern "C" CLAP_EXPORT unsigned cw_test_mpe_zone(){return mpeZoneCount;}
extern "C" CLAP_EXPORT double cw_test_mpe(unsigned channel){return channel<16?observedMpeHz[channel]:-1;}
extern "C" CLAP_EXPORT unsigned cw_test_flush(bool request) {
    if (request) {
        auto *ext = static_cast<const clap_host_params_t *>(testHost->get_extension(testHost, CLAP_EXT_PARAMS));
        if (!ext) return 0;
        ext->request_flush(testHost);
    }
    return flushCount;
}
extern "C" CLAP_EXPORT bool cw_test_dirty() {
    auto *ext=static_cast<const clap_host_state_t *>(testHost->get_extension(testHost,CLAP_EXT_STATE));
    if (!ext) return false;
    ext->mark_dirty(testHost);return true;
}
struct TestPlugin {
    const clap_host_t *host;
    clap_plugin_t plugin{};
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
    static constexpr double nativeWithMpeGain = .8125;
    static constexpr double nativeOnlyGain = .625;
    static constexpr double separateMpeGain = .875;
    static constexpr double replacedSeparateMpeGain = .9375;
    static constexpr double reorderedSeparateMpeGain = .96875;
    static bool hasSeparateMpePort(double gain) {
        return gain==separateMpeGain || gain==replacedSeparateMpeGain || gain==reorderedSeparateMpeGain;
    }
    double rate = 48000, gain = .75, pendingGain=.75;
    bool pendingNoteMode=false,active=false,dynamicMono=false,pendingMono=false,reorderedMpeRoute=false;
    std::array<unsigned,16> nrpnValue=[] {std::array<unsigned,16> v{};v.fill(16383);return v;}();
    std::array<double,16> toneScale=[] {std::array<double,16> v{};v.fill(1);return v;}();
    std::array<unsigned,16> relativeValue=[] {std::array<unsigned,16> v{};v.fill(128);return v;}();
    std::array<double,16> relativeScale=[] {std::array<double,16> v{};v.fill(1);return v;}();
#else
    double rate = 48000, gain = .5;
#endif
    bool outputGesture=false;
    bool reversedAux=false,tripleOutputs=false,manyOutputs=false,layoutRestorePending=false;
#ifdef CW_WORKER_LAYOUT_STATE_TEST
    std::atomic<unsigned> portNameRequest{0};
    unsigned lastPortNameRequest=0;
    bool renamedPorts=false,layoutActive=false,allowLiveNameQuery=false;
    clap_id layoutTimer=CLAP_INVALID_ID;
    unsigned portConfigurationChange=0;
#endif
    struct Voice {
        int id = -1, key = 69;
        double phase = 0, hz = 440, velocity = 0;
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
        int sourceChannel=0;
        double pressure=0,brightness=64./127;
#elif defined(CW_WORKER_STATE_LATENCY_TEST) && !defined(CW_WORKER_RESTART_TEST)
        int sourceChannel=0;
#endif
    };
    std::array<Voice, 128> voices;
    std::array<double,128> mtsHz{};
    std::array<double,4096> attackHz{};
    std::array<unsigned,16> perNoteRange{};
    std::array<int,16> bend{},bendRange{},rpnMsb{},rpnLsb{};
#if defined(CW_WORKER_MPE_SOURCE_TEST) || defined(CW_WORKER_DYNAMIC_MPE_SOURCE_TEST)
    std::array<double,16> channelVolume=[] {std::array<double,16> values{};values.fill(1);return values;}();
    std::array<unsigned,16> sourceNrpnMsb{},sourceNrpnLsb{},sourceDataMsb{},sourceDataLsb{};
    std::array<bool,16> sourceNrpn{};
#endif
#ifdef CW_WORKER_STATE_LATENCY_TEST
    std::array<std::array<float, 128>, 2> delay{};
    unsigned activeLatency=64;
#ifndef CW_WORKER_RESTART_TEST
    std::array<double,16> channelVolume=[] {std::array<double,16> values{};values.fill(1);return values;}();
#endif
#else
    std::array<std::array<float, 64>, 2> delay{};
#endif
    unsigned delayIndex = 0, processCount = 0;
    std::thread::id processingThread;
    bool restartSent = false;
#ifdef CW_WORKER_MAIN_STALL_TEST
    std::atomic<bool> mainStalled{false},mainThreadValid{true};
#endif
#ifdef CW_WORKER_GUI_TEST
    HWND guiWindow=nullptr,guiParent=nullptr;std::uint32_t guiWidth=640,guiHeight=320;bool guiResizeOkay=false,guiHideSeen=false;
#ifdef CW_EDITOR_LIFECYCLE_TEST
    unsigned guiShows=0,guiHides=0;
#endif
    static LRESULT CALLBACK guiProc(HWND window,UINT message,WPARAM w,LPARAM l){
        auto *instance=reinterpret_cast<TestPlugin *>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE){instance=static_cast<TestPlugin *>(reinterpret_cast<CREATESTRUCTW *>(l)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(instance));}
        if(message==WM_TIMER && instance){
            KillTimer(window,1);auto *hostGui=static_cast<const clap_host_gui_t *>(instance->host->get_extension(instance->host,CLAP_EXT_GUI));
            instance->guiResizeOkay=hostGui && !hostGui->request_resize(instance->host,0,360) && !hostGui->request_resize(instance->host,17000,360) && hostGui->request_resize(instance->host,720,360);
            RECT rect{};instance->guiResizeOkay=instance->guiResizeOkay && GetClientRect(instance->guiParent,&rect) && rect.right==720 && rect.bottom==360;
            if(instance->guiResizeOkay){instance->guiWidth=720;instance->guiHeight=360;SetWindowPos(window,nullptr,0,0,720,360,SWP_NOZORDER|SWP_NOACTIVATE);}
            instance->gain=instance->guiResizeOkay?.73:.13;
            auto *state=static_cast<const clap_host_state_t *>(instance->host->get_extension(instance->host,CLAP_EXT_STATE));if(state)state->mark_dirty(instance->host);
            instance->host->request_callback(instance->host);PostMessageW(instance->guiParent,WM_CLOSE,0,0);return 0;
        }
        return DefWindowProcW(window,message,w,l);
    }
#endif
    static TestPlugin &self(const clap_plugin_t *p) {
        return *static_cast<TestPlugin *>(p->plugin_data);
    }
#ifdef CW_EDITOR_LIFECYCLE_TEST
    static void auditGuiThread(const clap_plugin_t *p){auto &s=self(p);auto *threads=static_cast<const clap_host_thread_check_t *>(s.host->get_extension(s.host,CLAP_EXT_THREAD_CHECK));if(!threads || !threads->is_main_thread(s.host))++editor_fixture::clapWrongThread;}
#endif
    static clap_process_status process(const clap_plugin_t *p, const clap_process_t *data) {
#if defined(CW_WORKER_MULTIINPUT_TEST) && defined(_WIN64)
        if(data->frames_count==17 && !stoppedCaptureGate(L"-render"))return CLAP_PROCESS_ERROR;
#endif
        if(renderGateArmed.exchange(false)){renderGateEntered.store(true);while(!renderGateReleased.load())std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        auto &s = self(p);
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
        if(!s.active)return CLAP_PROCESS_ERROR;
#endif
        s.processingThread=std::this_thread::get_id();
        ++s.processCount;
#ifdef CW_WORKER_RESTART_TEST
        // After asking for a rebuild the adapter must stop calling process on
        // this instance. The changed gain is persisted by the normal state API.
        if(s.restartSent)return CLAP_PROCESS_ERROR;
#ifdef CW_WORKER_STATE_LATENCY_TEST
        // Gain .625 is the mixer fixture: let the dry history fill before requesting restart.
        const bool restartDue=s.gain==.625?s.processCount>=24:
            renderMode!=CLAP_RENDER_OFFLINE || s.processCount>=2;
#else
        constexpr bool restartDue=true;
#endif
        if(restartDue && s.gain!=.25){s.gain=.25;s.restartSent=true;s.host->request_restart(s.host);}
#endif
#ifdef CW_WORKER_TRANSPORT_TEST
        const auto *t=data->transport;
        if(!t || t->tsig_num!=7 || t->tsig_denom!=8 || !(t->flags&CLAP_TRANSPORT_IS_PLAYING) || !(t->flags&CLAP_TRANSPORT_IS_LOOP_ACTIVE) || std::abs(t->tempo_inc-.001)>1e-12 || t->loop_start_beats!=4*CLAP_BEATTIME_FACTOR || t->loop_end_beats!=12*CLAP_BEATTIME_FACTOR)return CLAP_PROCESS_ERROR;
        const double cursor=(t->tempo-123)/.001;
        const double expectedBeat=8+(123*cursor+.0005*cursor*cursor)/(60*s.rate);
        if(cursor<-.001 || cursor>256 || std::abs(double(t->song_pos_beats)/CLAP_BEATTIME_FACTOR-expectedBeat)>1e-8)return CLAP_PROCESS_ERROR;
#endif

        if((renderPolicy&8388608) && s.processCount==100){
            auto *tail=static_cast<const clap_host_tail_t *>(s.host->get_extension(s.host,CLAP_EXT_TAIL));
            if(!tail)return CLAP_PROCESS_ERROR;
            tail->changed(s.host);
        }
        if(data->transport){
            const auto &t=*data->transport;
            observedTransport[0].store(t.tempo,std::memory_order_relaxed);
            observedTransport[1].store(t.tempo_inc,std::memory_order_relaxed);
            observedTransport[2].store(double(t.song_pos_beats)/CLAP_BEATTIME_FACTOR,std::memory_order_relaxed);
            observedTransport[3].store(data->frames_count,std::memory_order_relaxed);
        }
        if (renderPolicy & 256) s.host->request_restart(s.host);
        if (renderPolicy & 64) return CLAP_PROCESS_ERROR;
        if ((renderPolicy & 4) && !s.restartSent && (!(renderPolicy & 16) || s.processCount >= 2)) {
            s.restartSent = true;
            if (renderPolicy & 8) s.host->request_callback(s.host);
            else s.host->request_restart(s.host);
        }
        if (renderPolicy & 1024) {
            clap_event_param_value_t event{};
            event.header={sizeof(event),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,0};
            event.param_id=0;event.note_id=event.port_index=event.channel=event.key=-1;event.value=.63;
            if (!data->out_events->try_push(data->out_events,&event.header)) return CLAP_PROCESS_ERROR;
            s.gain=.63;
            event.header.size=sizeof(clap_event_header_t);
            if (data->out_events->try_push(data->out_events,&event.header)) return CLAP_PROCESS_ERROR;
            event.header.size=sizeof(event);event.note_id=2;
            if (data->out_events->try_push(data->out_events,&event.header)) return CLAP_PROCESS_ERROR;
            event.note_id=-1;event.header.type=CLAP_EVENT_MIDI;
            if (data->out_events->try_push(data->out_events,&event.header)) return CLAP_PROCESS_ERROR;
        }
        if(renderPolicy&32768){
            clap_event_param_gesture_t gesture{};gesture.param_id=0;
            gesture.header={sizeof(gesture),std::min(8u,data->frames_count-1),CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_GESTURE_BEGIN,0};
            if(!s.outputGesture){if(!data->out_events->try_push(data->out_events,&gesture.header))return CLAP_PROCESS_ERROR;s.outputGesture=true;}
            clap_event_param_value_t value{};value.header={sizeof(value),std::min(16u,data->frames_count-1),CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,0};
            value.param_id=0;value.note_id=value.port_index=value.channel=value.key=-1;value.value=.8;
            if(!data->out_events->try_push(data->out_events,&value.header))return CLAP_PROCESS_ERROR;s.gain=.8;
            if(renderPolicy&65536){gesture.header.time=std::min(24u,data->frames_count-1);gesture.header.type=CLAP_EVENT_PARAM_GESTURE_END;
                if(!data->out_events->try_push(data->out_events,&gesture.header))return CLAP_PROCESS_ERROR;s.outputGesture=false;}
        }
        if(renderPolicy&8192){
            clap_event_param_gesture_t gesture{};gesture.param_id=0;
            const auto flags=std::uint32_t((renderPolicy&16384)?CLAP_EVENT_DONT_RECORD:0);
            gesture.header={sizeof(gesture),std::min(8u,data->frames_count-1),CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_GESTURE_BEGIN,flags};
            if(!data->out_events->try_push(data->out_events,&gesture.header))return CLAP_PROCESS_ERROR;
            if(data->out_events->try_push(data->out_events,&gesture.header))return CLAP_PROCESS_ERROR;
            clap_event_param_value_t event{};
            event.header={sizeof(event),std::min(16u,data->frames_count-1),CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,flags};
            event.param_id=0;event.note_id=event.port_index=event.channel=event.key=-1;event.value=(renderPolicy&4096)?12:.8;
            if(!data->out_events->try_push(data->out_events,&event.header))return CLAP_PROCESS_ERROR;
            s.gain=event.value;
            event.param_id=99;if(data->out_events->try_push(data->out_events,&event.header))return CLAP_PROCESS_ERROR;
            event.param_id=0;event.value=100;if(data->out_events->try_push(data->out_events,&event.header))return CLAP_PROCESS_ERROR;
            event.value=.5;event.header.time=data->frames_count;if(data->out_events->try_push(data->out_events,&event.header))return CLAP_PROCESS_ERROR;
            gesture.header.time=std::min(24u,data->frames_count-1);gesture.header.type=CLAP_EVENT_PARAM_GESTURE_END;
            if(!data->out_events->try_push(data->out_events,&gesture.header))return CLAP_PROCESS_ERROR;
            if(data->out_events->try_push(data->out_events,&gesture.header))return CLAP_PROCESS_ERROR;
        }
        auto *check = static_cast<const clap_host_thread_check_t *>(s.host->get_extension(s.host,CLAP_EXT_THREAD_CHECK));
        const bool onAudioThread = check && check->is_audio_thread(s.host);
        processThreadValid.store(onAudioThread, std::memory_order_relaxed);
        if (!onAudioThread) return CLAP_PROCESS_ERROR;
        int pendingNote=-1;
        double pendingHz=0;
        for (std::uint32_t e = 0; e < data->in_events->size(data->in_events); ++e) {
            auto *h = data->in_events->get(data->in_events, e);
            if(h->type==CLAP_EVENT_MIDI2){
                // The first input of this two-port fixture receives UMP.
                // Decode independently of the host and require detach, pitch,
                // then note-on. A held pitch must address an existing note.
                if(!(renderPolicy&16777216) || h->size!=sizeof(clap_event_midi2_t))return CLAP_PROCESS_ERROR;
                const auto &event=*reinterpret_cast<const clap_event_midi2_t *>(h);
                const auto first=event.data[0],value=event.data[1];
                if(event.port_index || first>>24!=0x40 || event.data[2] || event.data[3])return CLAP_PROCESS_ERROR;
                const int status=(first>>20)&15,channel=(first>>16)&15,key=(first>>8)&255;
                const int id=(channel<<8)|key;
                auto voice=std::find_if(s.voices.begin(),s.voices.end(),[&](const auto &v){return v.id==id;});
                if(status==15 && (first&255)==3 && !value && voice==s.voices.end()){
                    pendingNote=id;
                    pendingHz=0;
                }else if(status==2 && (first&65535)==7){
                    s.perNoteRange[channel]=value>>25;
                }else if(status==9 && (first&255)==3 && value>>16 && pendingNote==id &&
                         s.perNoteRange[channel]==48){
                    auto slot=std::find_if(s.voices.begin(),s.voices.end(),[](const auto &v){return v.id<0;});
                    if(slot==s.voices.end())return CLAP_PROCESS_ERROR;
                    s.attackHz[id]=440*std::exp2(((value&65535)/512.-69)/12);
                    *slot={id,key,0,s.attackHz[id],(value>>16)/65535.};
                    pendingNote=-1;
                }else if(status==6 && voice!=s.voices.end() && s.attackHz[id]){
                    voice->hz=s.attackHz[id]*std::exp2((value/2147483648.-1)*s.perNoteRange[channel]/12);
                }else if(status==0 && (first&255)==3){
                    const auto hz=440*std::exp2((value/33554432.0-69)/12);
                    if(pendingNote==id)pendingHz=hz;
                    else if(voice!=s.voices.end())voice->hz=hz;
                    else return CLAP_PROCESS_ERROR;
                }else if(status==9 && !(first&255) && value>>16 && pendingNote==id && pendingHz>0){
                    auto slot=std::find_if(s.voices.begin(),s.voices.end(),[](const auto &v){return v.id<0;});
                    if(slot==s.voices.end())return CLAP_PROCESS_ERROR;
                    *slot={id,key,0,pendingHz,(value>>16)/65535.};
                    pendingNote=-1;
                }else if(status==8 && voice!=s.voices.end())voice->id=-1;
                else if(status==10 && voice!=s.voices.end())observedPressure[channel]=value/4294967295.;
                else if(status==11 && key==64)observedBrightness[channel]=value/4294967295.;
                else return CLAP_PROCESS_ERROR;
                observedMpeHz={};
                for(const auto &v:s.voices)if(v.id>=0)observedMpeHz[v.id>>8]=v.hz;
                continue;
            }
            if(renderPolicy&(16777216|67108864)){
                const auto expectedPort=(renderPolicy&67108864)?(s.gain<.5?1:0):1;
                if(h->type==CLAP_EVENT_MIDI && reinterpret_cast<const clap_event_midi_t *>(h)->port_index!=expectedPort)return CLAP_PROCESS_ERROR;
                if((h->type==CLAP_EVENT_NOTE_ON || h->type==CLAP_EVENT_NOTE_OFF) && reinterpret_cast<const clap_event_note_t *>(h)->port_index!=expectedPort)return CLAP_PROCESS_ERROR;
                if(h->type==CLAP_EVENT_NOTE_EXPRESSION && reinterpret_cast<const clap_event_note_expression_t *>(h)->port_index!=expectedPort)return CLAP_PROCESS_ERROR;
            }
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
            if(hasSeparateMpePort(s.gain)){
                if(h->type==CLAP_EVENT_MIDI){
                    const auto &event=*reinterpret_cast<const clap_event_midi_t *>(h);
                    const auto status=event.data[0]&0xf0;
                    const auto expectedMpePort=s.reorderedMpeRoute?2u:1u;
                    if((event.port_index!=0 && event.port_index!=expectedMpePort) ||
                       (event.port_index==0 && status!=0xc0 && (status!=0xb0 || event.data[1]!=7)))
                        return CLAP_PROCESS_ERROR;
                }
                if((h->type==CLAP_EVENT_NOTE_ON || h->type==CLAP_EVENT_NOTE_OFF) &&
                   reinterpret_cast<const clap_event_note_t *>(h)->port_index!=0)return CLAP_PROCESS_ERROR;
                if(h->type==CLAP_EVENT_NOTE_EXPRESSION &&
                   reinterpret_cast<const clap_event_note_expression_t *>(h)->port_index!=0)return CLAP_PROCESS_ERROR;
            } else
#endif
            if (renderPolicy & 134217728) {
                const bool mpe=s.gain<.5;
                if(mpe && (h->type==CLAP_EVENT_NOTE_ON || h->type==CLAP_EVENT_NOTE_OFF || h->type==CLAP_EVENT_NOTE_EXPRESSION))return CLAP_PROCESS_ERROR;
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                if(s.gain==nativeOnlyGain && (h->type==CLAP_EVENT_MIDI || h->type==CLAP_EVENT_MIDI_SYSEX))
                    return CLAP_PROCESS_ERROR;
                if(!mpe && s.gain!=nativeWithMpeGain && h->type==CLAP_EVENT_MIDI){
                    const auto status=reinterpret_cast<const clap_event_midi_t *>(h)->data[0]&0xf0;
                    if(status!=0xb0 && status!=0xc0)return CLAP_PROCESS_ERROR;
                }
#else
                if(!mpe && !(renderPolicy&512) && h->type==CLAP_EVENT_MIDI)return CLAP_PROCESS_ERROR;
#endif
            }
            if(renderPolicy==512 && h->type==CLAP_EVENT_MIDI_SYSEX){
                const auto &sysex=*reinterpret_cast<const clap_event_midi_sysex_t *>(h);
                const auto *b=sysex.buffer;
                if(sysex.size!=12 || b[0]!=240 || b[1]!=127 || b[2]!=127 || b[3]!=8 || b[4]!=2 ||
                   b[5] || b[6]!=1 || b[7]>=128 || b[11]!=247)return CLAP_PROCESS_ERROR;
                const auto key=b[7];
                s.mtsHz[key]=440*std::exp2((b[8]+b[9]/128.+b[10]/16384.-69)/12);
                for(auto &v:s.voices)if(v.id>=0 && v.key==key)
                    observedMpeHz[v.id>>8]=v.hz=s.mtsHz[key];
                continue;
            }
            if (h->type == CLAP_EVENT_MIDI) {
                auto *m = reinterpret_cast<const clap_event_midi_t *>(h);
                const int channel=m->data[0]&15,status=m->data[0]&0xf0;
                if(status==0xb0){
#if defined(CW_WORKER_MPE_SOURCE_TEST) || defined(CW_WORKER_DYNAMIC_MPE_SOURCE_TEST)
                    if(m->data[1]==7)s.channelVolume[channel]=m->data[2]/127.;
                    if(m->data[1]==99){s.sourceNrpnMsb[channel]=m->data[2];s.sourceNrpn[channel]=true;}
                    if(m->data[1]==98){s.sourceNrpnLsb[channel]=m->data[2];s.sourceNrpn[channel]=true;}
                    if(m->data[1]==100 || m->data[1]==101)s.sourceNrpn[channel]=false;
                    if(m->data[1]==6)s.sourceDataMsb[channel]=m->data[2];
                    if(m->data[1]==38)s.sourceDataLsb[channel]=m->data[2];
                    if((m->data[1]==6 || m->data[1]==38) && s.sourceNrpn[channel] && s.sourceNrpnMsb[channel]==1 && s.sourceNrpnLsb[channel]==2){
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                        auto &value=s.nrpnValue[channel];value=m->data[1]==6?((value&127)|(unsigned(m->data[2])<<7)):((value&16256)|m->data[2]);s.toneScale[channel]=value/16383.;
#else
                        s.gain=(128*s.sourceDataMsb[channel]+s.sourceDataLsb[channel])/16383.;
#endif
                    }
                    if(m->data[1]==120)for(auto &voice:s.voices)if(channel==0 || (voice.id>>8)==channel)voice.id=-1;
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                    if((m->data[1]==96 || m->data[1]==97) && s.sourceNrpn[channel] && s.sourceNrpnMsb[channel]==1 && s.sourceNrpnLsb[channel]==3){auto &value=s.relativeValue[channel];value=m->data[1]==96?std::min(16383u,value+1):(value?value-1:0);s.relativeScale[channel]=value/128.;}
#endif
#endif
#if defined(CW_WORKER_STATE_LATENCY_TEST) && !defined(CW_WORKER_RESTART_TEST)
                    if(m->data[1]==7)s.channelVolume[channel]=m->data[2]/127.;
#endif
                    if(m->data[1]==74){
                        observedBrightness[channel]=m->data[2]/127.;
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                        for(auto &v:s.voices)if(v.id>=0 && v.sourceChannel==channel)v.brightness=observedBrightness[channel];
#endif
                    }
                    if(m->data[1]==101)s.rpnMsb[channel]=m->data[2];
                    if(m->data[1]==100)s.rpnLsb[channel]=m->data[2];
                    if(m->data[1]==6 && channel==0 && s.rpnMsb[channel]==0 && s.rpnLsb[channel]==6)++mpeZoneCount;
                    if(m->data[1]==6 && s.rpnMsb[channel]==0 && s.rpnLsb[channel]==0)s.bendRange[channel]=m->data[2];
#ifdef CW_WORKER_LAYOUT_STATE_TEST
                } else if(status==0xc0){
                    const bool expanded=m->data[1]==1;
                    if(expanded!=s.tripleOutputs){s.gain=expanded?.25:.5;s.host->request_restart(s.host);}
#endif
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                } else if(status==0xc0){
                    s.pendingGain=m->data[1]==1?.25:.75;
                    if(m->data[1]==2){s.pendingGain=.25;s.pendingMono=true;}
                    // Program 3 replaces the MIDI-MPE port at the same index.
                    if(m->data[1]==3)s.pendingGain=.375;
                    // Program 4 withdraws raw MIDI without replacing the native port.
                    if(m->data[1]==4)s.pendingGain=nativeOnlyGain;
                    // Program 5 replaces only the separately declared MPE input.
                    if(m->data[1]==5 && hasSeparateMpePort(s.gain))s.pendingGain=replacedSeparateMpeGain;
                    // Program 6 swaps two MPE inputs without changing their IDs.
                    if(m->data[1]==6 && s.gain==replacedSeparateMpeGain)s.pendingGain=reorderedSeparateMpeGain;
                    const bool portReplaced=((s.pendingGain==.375)!=(s.gain==.375)) ||
                        ((s.pendingGain==replacedSeparateMpeGain)!=(s.gain==replacedSeparateMpeGain)) ||
                        ((s.pendingGain==reorderedSeparateMpeGain)!=(s.gain==reorderedSeparateMpeGain));
                    const bool dialectsChanged=(s.pendingGain<.5)!=(s.gain<.5) ||
                        (s.pendingGain==nativeOnlyGain)!=(s.gain==nativeOnlyGain) ||
                        (s.pendingGain==nativeWithMpeGain)!=(s.gain==nativeWithMpeGain) ||
                        hasSeparateMpePort(s.pendingGain)!=hasSeparateMpePort(s.gain);
                    if(dialectsChanged || portReplaced){s.pendingNoteMode=true;s.host->request_restart(s.host);}else s.gain=s.pendingGain;
#endif
                } else if(status==0xd0){observedPressure[channel]=m->data[1]/127.;
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                    for(auto &v:s.voices)if(v.id>=0 && v.sourceChannel==channel)v.pressure=observedPressure[channel];
#endif
                } else if(status==0xe0){
                    s.bend[channel]=(m->data[1]|(m->data[2]<<7))-8192;
                    for(auto &v:s.voices)if(v.id>=0 && (v.id>>8)==channel)
                        v.hz=440*std::exp2((v.key-69+s.bend[channel]*s.bendRange[channel]/8192.)/12.);
                } else {
                    const bool on=status==0x90 && m->data[2]!=0;
                    const int id=(channel<<8)|m->data[1];
                    if(on){for(auto &v:s.voices)if(v.id<0){v={id,m->data[1],0,440*std::exp2((m->data[1]-69+s.bend[channel]*s.bendRange[channel]/8192.)/12.),m->data[2]/127.};
                        if(s.mtsHz[v.key])v.hz=s.mtsHz[v.key];
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                        v.sourceChannel=channel;
#endif
                        break;}}
                    else if(status==0x80 || status==0x90)for(auto &v:s.voices)if(v.id==id)v.id=-1;
                }
                observedMpeHz={};for(const auto &v:s.voices)if(v.id>=0)observedMpeHz[v.id>>8]=v.hz;
            } else if (h->type == CLAP_EVENT_NOTE_ON) {
                auto *n = reinterpret_cast<const clap_event_note_t *>(h);
                for (auto &v : s.voices)
                    if (v.id < 0) {
                        v = {n->note_id, n->key, 0, 440 * std::exp2((n->key - 69) / 12.),
                             n->velocity};
#if defined(CW_WORKER_DYNAMIC_MPE_SOURCE_TEST) || (defined(CW_WORKER_STATE_LATENCY_TEST) && !defined(CW_WORKER_RESTART_TEST))
                        v.sourceChannel=n->channel;
#endif
                        break;
                    }
            } else if (h->type == CLAP_EVENT_NOTE_OFF) {
                auto *n = reinterpret_cast<const clap_event_note_t *>(h);
                for (auto &v : s.voices)
                    if (v.id == n->note_id)
                        v.id = -1;
            } else if (h->type == CLAP_EVENT_NOTE_EXPRESSION) {
                auto *n = reinterpret_cast<const clap_event_note_expression_t *>(h);
                if(n->expression_id==CLAP_NOTE_EXPRESSION_BRIGHTNESS && n->note_id>=0 && n->note_id<16)observedBrightness[n->note_id]=n->value;
                if(n->expression_id==CLAP_NOTE_EXPRESSION_PRESSURE && n->note_id>=0 && n->note_id<16)observedPressure[n->note_id]=n->value;
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                for(auto &v:s.voices)if(v.id==n->note_id){
                    if(n->expression_id==CLAP_NOTE_EXPRESSION_PRESSURE)v.pressure=n->value;
                    if(n->expression_id==CLAP_NOTE_EXPRESSION_BRIGHTNESS)v.brightness=n->value;
                }
#endif
                if(n->expression_id==CLAP_NOTE_EXPRESSION_TUNING)
                for (auto &v : s.voices)
                    if (v.id == n->note_id)
                        v.hz = 440 * std::exp2((v.key - 69 + n->value) / 12.);
            } else if (h->type == CLAP_EVENT_PARAM_VALUE)
                s.gain = reinterpret_cast<const clap_event_param_value_t *>(h)->value;
        }
#if defined(CW_WORKER_NATIVE_PORT_TEST) || defined(CW_WORKER_MPE_PORT_TEST)
        // Validate values in the child process, rather than observing a different parent DLL instance.
        if(s.processCount==1 || observedPressure[1]>.3){
            const bool mpe=(renderPolicy&131072)!=0;
            const double tolerance=mpe?1./127:1e-12;
            if(std::abs(observedPressure[1]-(s.processCount==1?.25:.4))>tolerance || std::abs(observedPressure[2]-.75)>tolerance ||
               std::abs(observedBrightness[1]-(s.processCount==1?.2:.4))>tolerance || std::abs(observedBrightness[2]-.8)>tolerance)
                return CLAP_PROCESS_ERROR;
        }
#endif
#if defined(CW_WORKER_EXPRESSION_STATE_TEST)
        if(s.gain<.5 && std::count_if(s.voices.begin(),s.voices.end(),[](const auto &v){return v.id>=0;})==2){
            const double tolerance=1./127;
            if(std::abs(observedPressure[1]-.25)>tolerance || std::abs(observedPressure[2]-.75)>tolerance ||
               std::abs(observedBrightness[1]-.2)>tolerance || std::abs(observedBrightness[2]-.8)>tolerance)
                return CLAP_PROCESS_ERROR;
        }
#endif
        for (std::uint32_t i = 0; i < data->frames_count; ++i) {
            double x = 0;
            for (auto &v : s.voices)
                if (v.id >= 0) {
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                    x += std::sin(v.phase)*v.velocity*.2*s.channelVolume[v.sourceChannel]*s.toneScale[v.sourceChannel]*s.relativeScale[v.sourceChannel]*(1+v.pressure)*(1+v.brightness-64./127)*(s.gain<.5?s.channelVolume[0]*s.toneScale[0]*s.relativeScale[0]:1);
#elif defined(CW_WORKER_MPE_SOURCE_TEST)
                    x += std::sin(v.phase)*v.velocity*.2*s.channelVolume[0]*s.channelVolume[v.id>>8];
#elif defined(CW_WORKER_STATE_LATENCY_TEST) && !defined(CW_WORKER_RESTART_TEST)
                    x += std::sin(v.phase)*v.velocity*.2*s.channelVolume[v.sourceChannel];
#else
                    x += std::sin(v.phase) * v.velocity * .2;
#endif
                    v.phase += 2 * std::numbers::pi * v.hz / s.rate;
                }
            if ((renderPolicy & 33554432) && (data->audio_outputs_count != 1 ||
                data->audio_outputs[0].channel_count != (s.gain < .5 ? 1u : 2u)))
                return CLAP_PROCESS_ERROR;
            for (std::uint32_t ch = 0; ch < data->audio_outputs[0].channel_count; ++ch) {
                float value = float(
                    (x + (data->audio_inputs_count ? data->audio_inputs[0].data32[std::min(ch,data->audio_inputs[0].channel_count-1)][i] : 0)) *
                    s.gain);
                if((renderPolicy&(536870912|1073741824)) && data->audio_inputs_count>1)value+=data->audio_inputs[1].data32[ch][i];
                data->audio_outputs[0].data32[ch][i] = s.delay[ch][s.delayIndex];
                s.delay[ch][s.delayIndex] = value;
            }
            if(data->audio_outputs_count>1){data->audio_outputs[1].data32[0][i]=(renderPolicy&524288)?data->audio_outputs[0].data32[0][i]*.5f:.125f;data->audio_outputs[1].data32[1][i]=(renderPolicy&524288)?data->audio_outputs[0].data32[1][i]*.5f:-.25f;}
            if(data->audio_outputs_count>2){
                data->audio_outputs[2].data32[0][i]=.3f;data->audio_outputs[2].data32[1][i]=.4f;
                if(s.reversedAux)for(int ch=0;ch<2;++ch)std::swap(data->audio_outputs[1].data32[ch][i],data->audio_outputs[2].data32[ch][i]);
            }
            for(std::uint32_t output=3;output<data->audio_outputs_count;++output){data->audio_outputs[output].data32[0][i]=float(output)/100;data->audio_outputs[output].data32[1][i]=-float(output)/50;}
#ifdef CW_WORKER_STATE_LATENCY_TEST
            s.delayIndex = (s.delayIndex + 1) % s.activeLatency;
#else
            s.delayIndex = (s.delayIndex + 1) % 64;
#endif
        }
#ifdef CW_WORKER_LAYOUT_STATE_TEST
        const unsigned portName=s.gain==.625?1u:s.gain==.375?2u:
            s.gain==.6875?3u:s.gain==.8125?4u:s.gain==.9375?5u:0u;
        if(portName && portName!=s.lastPortNameRequest){
            s.lastPortNameRequest=portName;
            s.portNameRequest.store(portName,std::memory_order_release);
            s.host->request_callback(s.host);
        }
#endif
        return CLAP_PROCESS_CONTINUE;
    }
    static const void *extension(const clap_plugin_t *, const char *id) {
#ifdef CW_WORKER_LAYOUT_STATE_TEST
        static const clap_plugin_timer_support_t timers{
            [](const clap_plugin_t *p,clap_id id){
                auto &ports=self(p);
                const auto *threads=static_cast<const clap_host_thread_check_t *>(ports.host->get_extension(ports.host,CLAP_EXT_THREAD_CHECK));
                const auto *owner=static_cast<const clap_host_timer_support_t *>(ports.host->get_extension(ports.host,CLAP_EXT_TIMER_SUPPORT));
                if(id!=ports.layoutTimer || !threads || !threads->is_main_thread(ports.host) ||
                   !owner || !owner->unregister_timer(ports.host,id))return;
                ports.layoutTimer=CLAP_INVALID_ID;
                if(const auto request=ports.portNameRequest.exchange(0,std::memory_order_acq_rel)){
                    ports.renamedPorts=request!=2;
                    ports.allowLiveNameQuery=true;
                    ports.portConfigurationChange=request;
                    const auto *audio=static_cast<const clap_host_audio_ports_t *>(ports.host->get_extension(ports.host,CLAP_EXT_AUDIO_PORTS));
                    if(audio)audio->rescan(ports.host,CLAP_AUDIO_PORTS_RESCAN_NAMES);
                }
            }
        };
        if(!std::strcmp(id,CLAP_EXT_TIMER_SUPPORT))return &timers;
#endif
        static const clap_plugin_audio_ports_t audio{
            [](const clap_plugin_t *p, bool input) -> std::uint32_t {
#ifdef CW_WORKER_LAYOUT_STATE_TEST
                if(self(p).layoutActive && !self(p).allowLiveNameQuery)return 0;
#endif
                return input && (renderPolicy&1073741824)?(self(p).gain<.5?0:2):input && (renderPolicy&536870912)?2:!input && self(p).manyOutputs?32:!input && self(p).tripleOutputs?3:!input && (renderPolicy&262144)?2:1;
            },
            [](const clap_plugin_t *p, std::uint32_t i, bool input, clap_audio_port_info_t *info) {
#ifdef CW_WORKER_LAYOUT_STATE_TEST
                if(self(p).layoutActive && !self(p).allowLiveNameQuery)return false;
#endif
                if (i >= (input && (renderPolicy&1073741824)?(self(p).gain<.5?0u:2u):input && (renderPolicy&536870912)?2u:!input && self(p).manyOutputs?32u:!input && self(p).tripleOutputs?3u:!input && (renderPolicy&262144)?2u:1u))
                    return false;
                *info = {};
                const auto identity=!input && self(p).tripleOutputs && self(p).reversedAux && i>0?3-i:i;
                info->id = 100+identity;
                std::strcpy(info->name,identity==0?"Main":identity==1?"Auxiliary":"Additional");
#ifdef CW_WORKER_LAYOUT_STATE_TEST
                if(self(p).renamedPorts)std::strcpy(info->name,input?"Renamed input":"Renamed output");
#endif
                info->flags = i?0:CLAP_AUDIO_PORT_IS_MAIN;
                if(input && i==1 && (renderPolicy&2147483648u))info->flags=CLAP_AUDIO_PORT_IS_MAIN;
                info->channel_count = 2;
                info->port_type = CLAP_PORT_STEREO;
                info->in_place_pair = 0;
#ifdef CW_WORKER_LAYOUT_STATE_TEST
                if(!input && i==0){
                    if(self(p).portConfigurationChange==3)info->flags|=CLAP_AUDIO_PORT_SUPPORTS_64BITS;
                    if(self(p).portConfigurationChange==4)info->port_type=nullptr;
                    if(self(p).portConfigurationChange==5)info->in_place_pair=CLAP_INVALID_ID;
                }
#endif
                if ((renderPolicy & 33554432) && self(p).gain < .5) {
                    info->id = 200 + identity;
                    info->channel_count = 1;
                    info->port_type = CLAP_PORT_MONO;
                }
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                if(self(p).dynamicMono){info->channel_count=1;info->port_type=CLAP_PORT_MONO;}
#endif
                return true;
            }};
        static const clap_plugin_note_ports_t notes{
            []([[maybe_unused]] const clap_plugin_t *p, bool input) -> std::uint32_t {
                if(!input)return 0;
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                if(hasSeparateMpePort(self(p).gain))return self(p).gain==separateMpeGain?2:3;
#endif
                return (renderPolicy&(16777216|67108864))?2:1;
            },
            [](const clap_plugin_t *p, std::uint32_t i, bool input, clap_note_port_info_t *info) {
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                if(!input || self(p).active)return false; // Full scans require deactivation.
                const auto gain=self(p).gain;
                if(i>0 && i<(gain==separateMpeGain?2u:3u) && hasSeparateMpePort(gain)){
                    *info={};
                    const unsigned selectedPort=gain==reorderedSeparateMpeGain?2u:1u;
                    info->id=gain==separateMpeGain?91u:(i==selectedPort?101u:102u);
                    info->supported_dialects=info->preferred_dialect=CLAP_NOTE_DIALECT_MIDI_MPE;
                    return true;
                }
#endif
                if (i>=((renderPolicy&(16777216|67108864))?2u:1u) || !input)
                    return false;
                *info = {};
                info->id = 90+i;
#ifdef CW_WORKER_MPE_PORT_TEST
                std::strcpy(info->name,i==0?"MIDI 2 input":"MIDI-MPE input");
#endif
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                if(self(p).gain==.375)info->id+=10;
#endif
                if((renderPolicy&67108864) && i!=(self(p).gain<.5?1u:0u)){info->supported_dialects=info->preferred_dialect=CLAP_NOTE_DIALECT_MIDI2;return true;}
                if((renderPolicy&16777216) && i==0){info->supported_dialects=info->preferred_dialect=CLAP_NOTE_DIALECT_MIDI2;return true;}
                info->supported_dialects = info->preferred_dialect = ((renderPolicy & 131072) || ((renderPolicy & 134217728) && self(p).gain<.5)) ? CLAP_NOTE_DIALECT_MIDI_MPE : (renderPolicy & 512) ? CLAP_NOTE_DIALECT_MIDI : CLAP_NOTE_DIALECT_CLAP;
#if defined(CW_WORKER_LAYOUT_STATE_TEST) || (defined(CW_WORKER_STATE_LATENCY_TEST) && !defined(CW_WORKER_RESTART_TEST))
                info->supported_dialects|=CLAP_NOTE_DIALECT_MIDI;
#endif
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
                if(gain>=.5){
                    info->supported_dialects=CLAP_NOTE_DIALECT_CLAP;
                    info->preferred_dialect=CLAP_NOTE_DIALECT_CLAP;
                    if(gain==nativeWithMpeGain)info->supported_dialects|=CLAP_NOTE_DIALECT_MIDI_MPE;
                    else if(gain!=nativeOnlyGain)info->supported_dialects|=CLAP_NOTE_DIALECT_MIDI;
                }
#endif
                return true;
            }};
        static const clap_plugin_params_t params{
            [](const clap_plugin_t *p) -> std::uint32_t {
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);++parameterMetadataCalls[0];
                if(parameterMetadataFault==1)return 8193; // One more than the host inventory limit.
                if(parameterMetadataFault==2)return UINT32_MAX;
#endif
                return 1;
            },
            [](const clap_plugin_t *p, std::uint32_t i, clap_param_info_t *info) {
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);++parameterMetadataCalls[1];
                if(parameterMetadataFault==3)return false;
#endif
                if (i)
                    return false;
                *info = {};
                info->id = 0;info->flags=CLAP_PARAM_IS_AUTOMATABLE;
                if((renderPolicy&268435456) && self(p).gain>.5)info->flags=CLAP_PARAM_IS_READONLY;
                std::strcpy(info->name, "Gain");
                info->min_value = 0;
                info->max_value = ((renderPolicy&4096) || ((renderPolicy&268435456) && self(p).gain<.5))?20:1;
                if(renderPolicy&4096)info->min_value=-20;
                info->default_value = .5;
                if (renderPolicy & 2048) info->flags |= CLAP_PARAM_REQUIRES_PROCESS;
#ifdef CW_EDITOR_LIFECYCLE_TEST
                if(parameterMetadataFault==4)info->id=CLAP_INVALID_ID;
                if(parameterMetadataFault==5)info->min_value=std::numeric_limits<double>::quiet_NaN();
                if(parameterMetadataFault==6)std::fill(std::begin(info->name),std::end(info->name),'x');
                if(parameterMetadataFault==7)info->default_value=2;
#endif
                return true;
            },
            [](const clap_plugin_t *p, clap_id id, double *v) {
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);++parameterMetadataCalls[2];
                if(parameterMetadataFault==8)return false;
#endif
                if (id)
                    return false;
                *v = self(p).gain;
#ifdef CW_EDITOR_LIFECYCLE_TEST
                if(parameterMetadataFault==9)*v=std::numeric_limits<double>::quiet_NaN();
                if(parameterMetadataFault==10)*v=2;
#endif
                return true;
            },
            nullptr,
            nullptr,
            [](const clap_plugin_t *p, const clap_input_events_t *in, const clap_output_events_t *) {
                auto *check = static_cast<const clap_host_thread_check_t *>(self(p).host->get_extension(self(p).host, CLAP_EXT_THREAD_CHECK));
                if (check && check->is_audio_thread(self(p).host)) {
                    ++flushCount;
                    for (std::uint32_t i=0;i<in->size(in);++i) {
                        const auto *h=in->get(in,i);
                        if (h && h->type==CLAP_EVENT_PARAM_VALUE) self(p).gain=reinterpret_cast<const clap_event_param_value_t *>(h)->value;
                    }
                }
            }};
        static const clap_plugin_state_t state{
            [](const clap_plugin_t *p, const clap_ostream_t *s) {
#if defined(CW_WORKER_MULTIINPUT_TEST) && defined(_WIN64)
                if(!stoppedCaptureGate(L"-save"))return false;
#endif
                if(!waitForStateGate(1))return false;
                if ((renderPolicy & 32) && self(p).gain > .7) return false;
                auto gain = self(p).gain;
                return s->write(s, &gain, sizeof(gain)) == sizeof(gain);
            },
            [](const clap_plugin_t *p, const clap_istream_t *s) {
                if(!waitForStateGate(6))return false;
                double gain = 0;
                if (s->read(s, &gain, sizeof(gain)) != sizeof(gain) || !std::isfinite(gain) || gain < 0 || gain > 1)
                    return false;
                self(p).gain = gain;
#ifdef CW_WORKER_LAYOUT_STATE_TEST
                self(p).layoutRestorePending=true;
#endif
#ifdef CW_WORKER_INPUT_STATE_TEST
                auto *ports=static_cast<const clap_host_audio_ports_t *>(self(p).host->get_extension(self(p).host,CLAP_EXT_AUDIO_PORTS));
                if(ports)ports->rescan(self(p).host,CLAP_AUDIO_PORTS_RESCAN_LIST);
#endif
                return true;
            }};
#ifdef CW_WORKER_GUI_TEST
        static const clap_plugin_gui_t gui{
            [](const clap_plugin_t *,const char *api,bool floating){
                if(!api || std::strcmp(api,CLAP_WINDOW_API_WIN32))return false;
#ifdef CW_EDITOR_LIFECYCLE_TEST
                return floating==bool(editor_fixture::clapMode&8192);
#else
                return !floating;
#endif
            },
            [](const clap_plugin_t *,const char **api,bool *floating){*api=CLAP_WINDOW_API_WIN32;*floating=false;return true;},
            [](const clap_plugin_t *p,const char *,[[maybe_unused]] bool floating){
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);
                if(editor_fixture::fault==5){auto &s=self(p);auto *g=static_cast<const clap_host_gui_t *>(s.host->get_extension(s.host,CLAP_EXT_GUI));g->request_resize(s.host,900,500);g->request_hide(s.host);g->closed(s.host,true);return false;}
                self(p).guiWidth=640;self(p).guiHeight=320;
                if(editor_fixture::fault==1)return false;
                if(floating){
                    // Refuse set_transient below. There is deliberately no
                    // host parent or embedded HWND to intercept input.
                    self(p).guiWindow=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",L"Floating CLAP fixture",
                        WS_POPUP,0,0,120,48,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
                    if(!self(p).guiWindow)return false;
                }
                ++editor_fixture::created;
#endif
                return true;},
            [](const clap_plugin_t *p){auto &s=self(p);if(s.guiWindow)DestroyWindow(s.guiWindow);s.guiWindow=nullptr;s.guiParent=nullptr;
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);
                if(editor_fixture::clapMode&256){auto *g=static_cast<const clap_host_gui_t *>(s.host->get_extension(s.host,CLAP_EXT_GUI));editor_fixture::clapDestroyAccept=unsigned(g->request_resize(s.host,950,550))|(unsigned(g->request_show(s.host))<<1)|(unsigned(g->request_hide(s.host))<<2);g->closed(s.host,true);}
                ++editor_fixture::destroyed;
#endif
            },
            [](const clap_plugin_t *p,double scale){
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);++editor_fixture::clapScaleCalls;if((editor_fixture::clapMode&512) && !editor_fixture::clapScaleRejected){editor_fixture::clapScaleRejected=true;return false;}editor_fixture::clapAcceptedScale=unsigned(scale*1000);
                if(editor_fixture::clapMode&1024){auto &s=self(p);auto *g=static_cast<const clap_host_gui_t *>(s.host->get_extension(s.host,CLAP_EXT_GUI));if(g->request_resize(s.host,760,380)){s.guiWidth=760;s.guiHeight=380;}}
                if(editor_fixture::clapMode&4096){
                    const auto &s=self(p);
                    const auto *hostGui=static_cast<const clap_host_gui_t *>(s.host->get_extension(s.host,CLAP_EXT_GUI));
                    // The plugin still reports its current viewport while its new size is queued.
                    return hostGui->request_resize(s.host,760,380);
                }
#endif
                return true;},
            [](const clap_plugin_t *p,std::uint32_t *width,std::uint32_t *height){
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);
                if(editor_fixture::fault==2)return false;
#endif
                *width=self(p).guiWidth;*height=self(p).guiHeight;return true;},
            [](const clap_plugin_t *){return true;},
            [](const clap_plugin_t *,clap_gui_resize_hints_t *hints){*hints={true,true,false,0,0};
#ifdef CW_EDITOR_LIFECYCLE_TEST
                const auto mode=editor_fixture::clapMode;if(mode&1)hints->can_resize_vertically=false;if(mode&2)hints->can_resize_horizontally=false;if(mode&4){hints->preserve_aspect_ratio=true;hints->aspect_ratio_width=16;hints->aspect_ratio_height=9;}if(mode&8)hints->can_resize_horizontally=hints->can_resize_vertically=false;
#endif
                return true;},
            [](const clap_plugin_t *,std::uint32_t *width,std::uint32_t *height){*width=std::clamp(*width,320u,1200u);*height=std::clamp(*height,200u,800u);
#ifdef CW_EDITOR_LIFECYCLE_TEST
                if(editor_fixture::clapMode&16)++*width;
#endif
                return true;},
            [](const clap_plugin_t *p,std::uint32_t width,std::uint32_t height){auto &s=self(p);
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);++editor_fixture::clapSetCalls;if((editor_fixture::clapMode&32) && !editor_fixture::clapSetRejected){editor_fixture::clapSetRejected=true;return false;}
#endif
                s.guiWidth=width;s.guiHeight=height;if(s.guiWindow)SetWindowPos(s.guiWindow,nullptr,0,0,width,height,SWP_NOZORDER|SWP_NOACTIVATE);
#ifdef CW_EDITOR_LIFECYCLE_TEST
                if(!editor_fixture::clapReentrySent && (editor_fixture::clapMode&(64|2048))){editor_fixture::clapReentrySent=true;if(editor_fixture::clapMode&64){auto *g=static_cast<const clap_host_gui_t *>(s.host->get_extension(s.host,CLAP_EXT_GUI));if(g->request_resize(s.host,width+16,height+8)){s.guiWidth=width+16;s.guiHeight=height+8;}}if(editor_fixture::clapMode&2048){RECT outer{};GetWindowRect(s.guiParent,&outer);SendMessageW(s.guiParent,WM_DPICHANGED,MAKELONG(144,144),reinterpret_cast<LPARAM>(&outer));}}
#endif
                return true;},
            [](const clap_plugin_t *p,const clap_window_t *window){auto &s=self(p);s.guiParent=static_cast<HWND>(window->win32);
#ifdef CW_EDITOR_LIFECYCLE_TEST
                editor_fixture::parent=s.guiParent;if(IsWindowVisible(s.guiParent))++editor_fixture::visibleAtAttach;
                if(editor_fixture::fault==3)return false;
#endif
                WNDCLASSW cls{};cls.lpfnWndProc=guiProc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"CentweaveWorkerGuiFixture";RegisterClassW(&cls);s.guiWindow=CreateWindowExW(0,cls.lpszClassName,L"Worker editor fixture",WS_CHILD|WS_VISIBLE,0,0,s.guiWidth,s.guiHeight,s.guiParent,nullptr,cls.hInstance,&s);return s.guiWindow!=nullptr;},
            [](const clap_plugin_t *,const clap_window_t *){return false;},
            [](const clap_plugin_t *,const char *){},
            [](const clap_plugin_t *p){auto &s=self(p);if(!s.guiWindow)return false;
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);++s.guiShows;
                // A visible child is a supported fallback even when show() returns false.
                if(editor_fixture::fault==4){ShowWindow(s.guiWindow,SW_HIDE);return false;}
                ShowWindow(s.guiWindow,s.guiParent?SW_SHOW:SW_SHOWNOACTIVATE);return true;
#else
                ShowWindow(s.guiWindow,SW_SHOW);return SetTimer(s.guiWindow,1,50,nullptr)!=0;
#endif
            },
            [](const clap_plugin_t *p){auto &s=self(p);
#ifdef CW_EDITOR_LIFECYCLE_TEST
                auditGuiThread(p);++s.guiHides;
                if(editor_fixture::fault==6)return false;
#endif
                s.guiHideSeen=true;if(s.guiWindow){KillTimer(s.guiWindow,1);ShowWindow(s.guiWindow,SW_HIDE);}return true;}
        };
        if(!std::strcmp(id,CLAP_EXT_GUI))return &gui;
#endif
        static const clap_plugin_tail_t tail{[](const clap_plugin_t *p) -> uint32_t {return (renderPolicy&8388608) && self(p).processCount>=100 ? 336000 : 240000;}};
        if (!std::strcmp(id,CLAP_EXT_TAIL))return &tail;
        static const clap_plugin_latency_t latency{
            [](const clap_plugin_t *p) -> std::uint32_t {
#ifdef CW_WORKER_STATE_LATENCY_TEST
                return self(p).activeLatency; // Matches the prepared audio delay above.
#else
                return 64;
#endif
            }};
        if (!std::strcmp(id, CLAP_EXT_LATENCY))
            return &latency;
        if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS))
            return &audio;
        if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS))
            return &notes;
        if (!std::strcmp(id, CLAP_EXT_PARAMS))
            return &params;
        if (!std::strcmp(id, CLAP_EXT_STATE))
            return &state;
        static const clap_plugin_render_t render{
            [](const clap_plugin_t *) {return bool(renderPolicy & 1);},
            [](const clap_plugin_t *, clap_plugin_render_mode mode) {
                if (renderPolicy & 2) return false;
                renderMode = mode;return true;
            }
        };
        if (!std::strcmp(id, CLAP_EXT_RENDER)) return &render;
        return nullptr;
    }
    TestPlugin(const clap_plugin_descriptor_t *d, const clap_host_t *h) : host(h),reversedAux(bool(renderPolicy&1048576)),tripleOutputs(bool(renderPolicy&2097152)),manyOutputs(bool(renderPolicy&4194304)) {
        ++liveInstances;
        if(renderPolicy&512)bendRange.fill(2);
        plugin.desc = d;
        plugin.plugin_data = this;
        plugin.init = [](const clap_plugin_t *p) {
#ifdef CW_EDITOR_LIFECYCLE_TEST
            editor_fixture::clapPlugin=p;
            editor_fixture::clapAction=[](unsigned action,unsigned value)->std::uintptr_t{
                auto *plugin=static_cast<const clap_plugin_t *>(editor_fixture::clapPlugin);if(!plugin)return 0;auto &s=self(plugin);auto *g=static_cast<const clap_host_gui_t *>(s.host->get_extension(s.host,CLAP_EXT_GUI));if(!g)return 0;
                switch(action){case 20:{const auto width=value&65535,height=value>>16;const bool accepted=g->request_resize(s.host,width,height);if(accepted){s.guiWidth=width;s.guiHeight=height;}return accepted;}
                    case 21:return g->request_show(s.host);case 22:return g->request_hide(s.host);case 23:g->closed(s.host,value!=0);return 1;case 24:g->resize_hints_changed(s.host);return 1;
                    case 25:return s.guiWidth|(s.guiHeight<<16);case 26:editor_fixture::clapMode=value;editor_fixture::clapSetRejected=editor_fixture::clapScaleRejected=editor_fixture::clapReentrySent=false;return 0;
                    case 27:return editor_fixture::clapSetCalls;case 28:return editor_fixture::clapScaleCalls;case 29:return editor_fixture::clapAcceptedScale;case 30:return editor_fixture::clapDestroyAccept;case 32:return editor_fixture::clapWrongThread;
                    // Producer-only path: do not mutate the fixture GUI model.
                    case 34:return g->request_resize(s.host,value&65535,value>>16);
                    case 35:return reinterpret_cast<std::uintptr_t>(s.guiWindow);
                    case 36:return s.guiShows;
                    case 37:return s.guiHides;
                    default:return 0;}
            };
#endif
            return true; };
        plugin.destroy = [](const clap_plugin_t *p) {
#ifdef CW_EDITOR_LIFECYCLE_TEST
            if(editor_fixture::clapPlugin==p){editor_fixture::clapPlugin=nullptr;editor_fixture::clapAction=nullptr;}
#endif
            auto &instance=self(p);
            auto *threads=static_cast<const clap_host_thread_check_t *>(instance.host->get_extension(instance.host,CLAP_EXT_THREAD_CHECK));
            if(threads && threads->is_main_thread(instance.host))++mainThreadDestructions;
            else ++wrongThreadDestructions;
            --liveInstances;
            delete &instance;
        };
        plugin.activate = [](const clap_plugin_t *p, double sr, std::uint32_t, std::uint32_t) {
            self(p).rate = sr;
#ifdef CW_WORKER_LAYOUT_STATE_TEST
            auto &layout=self(p);
            layout.layoutActive=true;
            if(layout.layoutRestorePending){
                layout.layoutRestorePending=false;
                layout.tripleOutputs=layout.reversedAux=layout.gain<.5;
                const auto *ports=static_cast<const clap_host_audio_ports_t *>(layout.host->get_extension(layout.host,CLAP_EXT_AUDIO_PORTS));
                if(ports)ports->rescan(layout.host,CLAP_AUDIO_PORTS_RESCAN_LIST);
            }
#endif
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
            auto *threads=static_cast<const clap_host_thread_check_t *>(self(p).host->get_extension(self(p).host,CLAP_EXT_THREAD_CHECK));if(!threads || !threads->is_main_thread(self(p).host))return false;self(p).active=true;
#endif
#ifdef CW_WORKER_STATE_LATENCY_TEST
            // Parameter changes request rebuilding; the prepared DSP latency
            // changes only at activation, never in the middle of a live block.
            self(p).activeLatency=self(p).gain<.5?128:64;
            self(p).delay={};self(p).delayIndex=0;
#ifdef CW_WORKER_RESTART_TEST
            self(p).restartSent=false;
#endif
#endif
            const auto *host=self(p).host;
            auto *latency=static_cast<const clap_host_latency_t *>(host->get_extension(host,CLAP_EXT_LATENCY));
            if(latency)latency->changed(host);
            return true;
        };
        plugin.deactivate = [](const clap_plugin_t *p) {
#ifdef CW_WORKER_LAYOUT_STATE_TEST
            self(p).layoutActive=self(p).allowLiveNameQuery=false;
#endif
#ifdef CW_WORKER_DYNAMIC_MPE_SOURCE_TEST
            auto &s=self(p);s.active=false;
            if(s.pendingNoteMode){
                s.reorderedMpeRoute=s.gain==replacedSeparateMpeGain && s.pendingGain==reorderedSeparateMpeGain;
                s.gain=s.pendingGain;s.dynamicMono=s.pendingMono;s.pendingNoteMode=false;
                auto *ports=static_cast<const clap_host_note_ports_t *>(s.host->get_extension(s.host,CLAP_EXT_NOTE_PORTS));
                if(ports)ports->rescan(s.host,CLAP_NOTE_PORTS_RESCAN_ALL);
            }
#endif
        };
        plugin.start_processing = [](const clap_plugin_t *p) {
            if (renderPolicy & 256) self(p).host->request_restart(self(p).host);
            return !(renderPolicy & 128);
        };
        plugin.stop_processing = [](const clap_plugin_t *p) {
            auto &instance=self(p);
            if(instance.processCount && instance.processingThread!=std::this_thread::get_id())++wrongThreadStops;
        };
        plugin.reset = [](const clap_plugin_t *p) {
            self(p).delay = {};
            self(p).delayIndex = 0;
            for (auto &v : self(p).voices)
                v.id = -1;
        };
#ifdef CW_WORKER_MAIN_STALL_TEST
        plugin.process=[](const clap_plugin_t *p,const clap_process_t *data) -> clap_process_status {
            auto &s=self(p);auto *check=static_cast<const clap_host_thread_check_t *>(s.host->get_extension(s.host,CLAP_EXT_THREAD_CHECK));
            if(!check || !check->is_audio_thread(s.host))return CLAP_PROCESS_ERROR;
            s.host->request_callback(s.host);const float marker=!s.mainThreadValid.load()? -1.f:s.mainStalled.load()? .25f:.125f;
            for(unsigned bus=0;bus<data->audio_outputs_count;++bus)for(unsigned channel=0;channel<data->audio_outputs[bus].channel_count;++channel)std::fill_n(data->audio_outputs[bus].data32[channel],data->frames_count,marker);
            return CLAP_PROCESS_CONTINUE;
        };
#elif defined(CW_WORKER_HANG_TEST)
        plugin.process=[](const clap_plugin_t *,const clap_process_t *) -> clap_process_status {Sleep(INFINITE);return CLAP_PROCESS_ERROR;};
#elif defined(CW_WORKER_CRASH_TEST)
        plugin.process = [](const clap_plugin_t *,const clap_process_t *) -> clap_process_status {
            TerminateProcess(GetCurrentProcess(),0xc0000005u);return CLAP_PROCESS_ERROR;
        };
#else
        plugin.process = process;
#endif
        plugin.get_extension = extension;
        plugin.on_main_thread = [](const clap_plugin_t *p) {
#ifdef CW_WORKER_LAYOUT_STATE_TEST
            auto &ports=self(p);
            if(ports.portNameRequest.load(std::memory_order_acquire) && ports.layoutTimer==CLAP_INVALID_ID){
                const auto *timers=static_cast<const clap_host_timer_support_t *>(ports.host->get_extension(ports.host,CLAP_EXT_TIMER_SUPPORT));
                if(timers)timers->register_timer(ports.host,20,&ports.layoutTimer);
            }
#endif
#ifdef CW_WORKER_MAIN_STALL_TEST
            auto &s=self(p);auto *check=static_cast<const clap_host_thread_check_t *>(s.host->get_extension(s.host,CLAP_EXT_THREAD_CHECK));
            s.mainThreadValid.store(check && check->is_main_thread(s.host));s.mainStalled.store(true);Sleep(300);s.mainStalled.store(false);
#endif
#ifdef CW_WORKER_GUI_TEST
            auto &s=self(p);auto *check=static_cast<const clap_host_thread_check_t *>(s.host->get_extension(s.host,CLAP_EXT_THREAD_CHECK));if(s.guiResizeOkay && s.guiHideSeen && !IsWindowVisible(s.guiParent) && check && check->is_main_thread(s.host))s.gain=.83;
#endif
            if ((renderPolicy & 12) == 12) self(p).host->request_restart(self(p).host);
        };
    }
};
static const char *features[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
static const clap_plugin_descriptor_t descriptor{CLAP_VERSION,
                                                 "org.centweave.test",
                                                 "Centweave Test Synth",
                                                 "BingAlpha",
                                                 "",
                                                 "",
                                                 "",
                                                 "1",
                                                 "Protocol fixture",
                                                 features};
static const clap_plugin_factory_t factory{
    [](const clap_plugin_factory_t *) -> std::uint32_t { return 1; },
    [](const clap_plugin_factory_t *, std::uint32_t i) -> const clap_plugin_descriptor_t * {
        return i ? nullptr : &descriptor;
    },
    [](const clap_plugin_factory_t *, const clap_host_t *host,
       const char *id) -> const clap_plugin_t * {
        if (std::strcmp(id, descriptor.id))
            return nullptr;
        testHost = host;processThreadValid = false;renderMode = CLAP_RENDER_REALTIME;
        return &(new TestPlugin(&descriptor,host))->plugin;
    }};
extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry{
    CLAP_VERSION, [](const char *) { return true; }, [] {},
    [](const char *id) -> const void * {
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &factory;
    }};
