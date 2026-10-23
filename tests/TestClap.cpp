// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Deterministic protocol fixture, not a user-facing instrument.
#if defined(CW_WORKER_CRASH_TEST) || defined(CW_WORKER_HANG_TEST) || defined(CW_WORKER_GUI_TEST) || defined(CW_WORKER_MAIN_STALL_TEST)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <atomic>
#include <thread>
#include <array>
#include <clap/clap.h>
#include <cmath>
#include <cstring>
#include <numbers>
static const clap_host_t *testHost = nullptr;
static std::atomic<unsigned> liveInstances{0},mainThreadDestructions{0},wrongThreadDestructions{0},wrongThreadStops{0};
extern "C" CLAP_EXPORT unsigned cw_test_lifecycle(unsigned index){
    return index==0?liveInstances.load():index==1?mainThreadDestructions.load():index==2?wrongThreadDestructions.load():wrongThreadStops.load();
}
static bool processThreadValid = false;
#if defined(CW_WORKER_EXPRESSION_STATE_TEST)
static unsigned renderPolicy = 512|134217728, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_NATIVE_PORT_TEST)
static unsigned renderPolicy = 16777216, renderMode = CLAP_RENDER_REALTIME;
#elif defined(CW_WORKER_MPE_PORT_TEST)
static unsigned renderPolicy = 16777216|131072, renderMode = CLAP_RENDER_REALTIME;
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
static std::array<double,4> observedTransport{};
extern "C" CLAP_EXPORT double cw_test_transport(unsigned i){return i<4?observedTransport[i]:-1;}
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
    double rate = 48000, gain = .5;
    bool outputGesture=false;
    bool reversedAux=false,tripleOutputs=false,manyOutputs=false;
    struct Voice {
        int id = -1, key = 69;
        double phase = 0, hz = 440, velocity = 0;
    };
    std::array<Voice, 128> voices;
    std::array<int,16> bend{},bendRange{},rpnMsb{},rpnLsb{};
    std::array<std::array<float, 64>, 2> delay{};
    unsigned delayIndex = 0, processCount = 0;
    std::thread::id processingThread;
    bool restartSent = false;
#ifdef CW_WORKER_MAIN_STALL_TEST
    std::atomic<bool> mainStalled{false},mainThreadValid{true};
#endif
#ifdef CW_WORKER_GUI_TEST
    HWND guiWindow=nullptr,guiParent=nullptr;std::uint32_t guiWidth=640,guiHeight=320;bool guiResizeOkay=false,guiHideSeen=false;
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
    static clap_process_status process(const clap_plugin_t *p, const clap_process_t *data) {
        auto &s = self(p);
        s.processingThread=std::this_thread::get_id();
        ++s.processCount;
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
        if(data->transport)observedTransport={data->transport->tempo,data->transport->tempo_inc,double(data->transport->song_pos_beats)/CLAP_BEATTIME_FACTOR,double(data->frames_count)};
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
        processThreadValid = check && check->is_audio_thread(s.host);
        if (!processThreadValid) return CLAP_PROCESS_ERROR;
        for (std::uint32_t e = 0; e < data->in_events->size(data->in_events); ++e) {
            auto *h = data->in_events->get(data->in_events, e);
            if(renderPolicy&(16777216|67108864)){
                const auto expectedPort=(renderPolicy&67108864)?(s.gain<.5?1:0):1;
                if(h->type==CLAP_EVENT_MIDI && reinterpret_cast<const clap_event_midi_t *>(h)->port_index!=expectedPort)return CLAP_PROCESS_ERROR;
                if((h->type==CLAP_EVENT_NOTE_ON || h->type==CLAP_EVENT_NOTE_OFF) && reinterpret_cast<const clap_event_note_t *>(h)->port_index!=expectedPort)return CLAP_PROCESS_ERROR;
                if(h->type==CLAP_EVENT_NOTE_EXPRESSION && reinterpret_cast<const clap_event_note_expression_t *>(h)->port_index!=expectedPort)return CLAP_PROCESS_ERROR;
            }
            if (renderPolicy & 134217728) {
                const bool mpe=s.gain<.5;
                if(mpe && (h->type==CLAP_EVENT_NOTE_ON || h->type==CLAP_EVENT_NOTE_OFF || h->type==CLAP_EVENT_NOTE_EXPRESSION))return CLAP_PROCESS_ERROR;
                if(!mpe && !(renderPolicy&512) && h->type==CLAP_EVENT_MIDI)return CLAP_PROCESS_ERROR;
            }
            if (h->type == CLAP_EVENT_MIDI) {
                auto *m = reinterpret_cast<const clap_event_midi_t *>(h);
                const int channel=m->data[0]&15,status=m->data[0]&0xf0;
                if(status==0xb0){
                    if(m->data[1]==74)observedBrightness[channel]=m->data[2]/127.;
                    if(m->data[1]==101)s.rpnMsb[channel]=m->data[2];
                    if(m->data[1]==100)s.rpnLsb[channel]=m->data[2];
                    if(m->data[1]==6 && channel==0 && s.rpnMsb[channel]==0 && s.rpnLsb[channel]==6)++mpeZoneCount;
                    if(m->data[1]==6 && s.rpnMsb[channel]==0 && s.rpnLsb[channel]==0)s.bendRange[channel]=m->data[2];
                } else if(status==0xd0){observedPressure[channel]=m->data[1]/127.;
                } else if(status==0xe0){
                    s.bend[channel]=(m->data[1]|(m->data[2]<<7))-8192;
                    for(auto &v:s.voices)if(v.id>=0 && (v.id>>8)==channel)
                        v.hz=440*std::exp2((v.key-69+s.bend[channel]*s.bendRange[channel]/8192.)/12.);
                } else {
                    const bool on=status==0x90 && m->data[2]!=0;
                    const int id=(channel<<8)|m->data[1];
                    if(on){for(auto &v:s.voices)if(v.id<0){v={id,m->data[1],0,440*std::exp2((m->data[1]-69+s.bend[channel]*s.bendRange[channel]/8192.)/12.),m->data[2]/127.};break;}}
                    else if(status==0x80 || status==0x90)for(auto &v:s.voices)if(v.id==id)v.id=-1;
                }
                observedMpeHz={};for(const auto &v:s.voices)if(v.id>=0)observedMpeHz[v.id>>8]=v.hz;
            } else if (h->type == CLAP_EVENT_NOTE_ON) {
                auto *n = reinterpret_cast<const clap_event_note_t *>(h);
                for (auto &v : s.voices)
                    if (v.id < 0) {
                        v = {n->note_id, n->key, 0, 440 * std::exp2((n->key - 69) / 12.),
                             n->velocity};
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
                    x += std::sin(v.phase) * v.velocity * .2;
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
            s.delayIndex = (s.delayIndex + 1) % 64;
        }
        return CLAP_PROCESS_CONTINUE;
    }
    static const void *extension(const clap_plugin_t *, const char *id) {
        static const clap_plugin_audio_ports_t audio{
            [](const clap_plugin_t *p, bool input) -> std::uint32_t { return input && (renderPolicy&1073741824)?(self(p).gain<.5?0:2):input && (renderPolicy&536870912)?2:!input && self(p).manyOutputs?16:!input && self(p).tripleOutputs?3:!input && (renderPolicy&262144)?2:1; },
            [](const clap_plugin_t *p, std::uint32_t i, bool input, clap_audio_port_info_t *info) {
                if (i >= (input && (renderPolicy&1073741824)?(self(p).gain<.5?0u:2u):input && (renderPolicy&536870912)?2u:!input && self(p).manyOutputs?16u:!input && self(p).tripleOutputs?3u:!input && (renderPolicy&262144)?2u:1u))
                    return false;
                *info = {};
                const auto identity=!input && self(p).tripleOutputs && self(p).reversedAux && i>0?3-i:i;
                info->id = 100+identity;
                std::strcpy(info->name,identity==0?"Main":identity==1?"Auxiliary":"Additional");
                info->flags = i?0:CLAP_AUDIO_PORT_IS_MAIN;
                if(input && i==1 && (renderPolicy&2147483648u))info->flags=CLAP_AUDIO_PORT_IS_MAIN;
                info->channel_count = 2;
                info->port_type = CLAP_PORT_STEREO;
                info->in_place_pair = 0;
                if ((renderPolicy & 33554432) && self(p).gain < .5) {
                    info->id = 200 + identity;
                    info->channel_count = 1;
                    info->port_type = CLAP_PORT_MONO;
                }
                return true;
            }};
        static const clap_plugin_note_ports_t notes{
            [](const clap_plugin_t *, bool input) -> std::uint32_t { return input ? ((renderPolicy&(16777216|67108864))?2:1) : 0; },
            [](const clap_plugin_t *p, std::uint32_t i, bool input, clap_note_port_info_t *info) {
                if (i>=((renderPolicy&(16777216|67108864))?2u:1u) || !input)
                    return false;
                *info = {};
                info->id = 90+i;
                if((renderPolicy&67108864) && i!=(self(p).gain<.5?1u:0u)){info->supported_dialects=info->preferred_dialect=CLAP_NOTE_DIALECT_MIDI2;return true;}
                if((renderPolicy&16777216) && i==0){info->supported_dialects=info->preferred_dialect=CLAP_NOTE_DIALECT_MIDI2;return true;}
                info->supported_dialects = info->preferred_dialect = ((renderPolicy & 131072) || ((renderPolicy & 134217728) && self(p).gain<.5)) ? CLAP_NOTE_DIALECT_MIDI_MPE : (renderPolicy & 512) ? CLAP_NOTE_DIALECT_MIDI : CLAP_NOTE_DIALECT_CLAP;
                return true;
            }};
        static const clap_plugin_params_t params{
            [](const clap_plugin_t *) -> std::uint32_t { return 1; },
            [](const clap_plugin_t *p, std::uint32_t i, clap_param_info_t *info) {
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
                return true;
            },
            [](const clap_plugin_t *p, clap_id id, double *v) {
                if (id)
                    return false;
                *v = self(p).gain;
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
                if ((renderPolicy & 32) && self(p).gain > .7) return false;
                auto gain = self(p).gain;
                return s->write(s, &gain, sizeof(gain)) == sizeof(gain);
            },
            [](const clap_plugin_t *p, const clap_istream_t *s) {
                double gain = 0;
                if (s->read(s, &gain, sizeof(gain)) != sizeof(gain) || !std::isfinite(gain) || gain < 0 || gain > 1)
                    return false;
                self(p).gain = gain;
                return true;
            }};
#ifdef CW_WORKER_GUI_TEST
        static const clap_plugin_gui_t gui{
            [](const clap_plugin_t *,const char *api,bool floating){return api && !std::strcmp(api,CLAP_WINDOW_API_WIN32) && !floating;},
            [](const clap_plugin_t *,const char **api,bool *floating){*api=CLAP_WINDOW_API_WIN32;*floating=false;return true;},
            [](const clap_plugin_t *,const char *,bool){return true;},
            [](const clap_plugin_t *p){auto &s=self(p);if(s.guiWindow)DestroyWindow(s.guiWindow);s.guiWindow=nullptr;s.guiParent=nullptr;},
            [](const clap_plugin_t *,double){return true;},
            [](const clap_plugin_t *p,std::uint32_t *width,std::uint32_t *height){*width=self(p).guiWidth;*height=self(p).guiHeight;return true;},
            [](const clap_plugin_t *){return true;},
            [](const clap_plugin_t *,clap_gui_resize_hints_t *hints){*hints={true,true,false,0,0};return true;},
            [](const clap_plugin_t *,std::uint32_t *width,std::uint32_t *height){*width=std::clamp(*width,320u,1200u);*height=std::clamp(*height,200u,800u);return true;},
            [](const clap_plugin_t *p,std::uint32_t width,std::uint32_t height){auto &s=self(p);s.guiWidth=width;s.guiHeight=height;if(s.guiWindow)SetWindowPos(s.guiWindow,nullptr,0,0,width,height,SWP_NOZORDER|SWP_NOACTIVATE);return true;},
            [](const clap_plugin_t *p,const clap_window_t *window){auto &s=self(p);s.guiParent=static_cast<HWND>(window->win32);WNDCLASSW cls{};cls.lpfnWndProc=guiProc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"CentweaveWorkerGuiFixture";RegisterClassW(&cls);s.guiWindow=CreateWindowExW(0,cls.lpszClassName,L"Worker editor fixture",WS_CHILD|WS_VISIBLE,0,0,s.guiWidth,s.guiHeight,s.guiParent,nullptr,cls.hInstance,&s);return s.guiWindow!=nullptr;},
            [](const clap_plugin_t *,const clap_window_t *){return false;},
            [](const clap_plugin_t *,const char *){},
            [](const clap_plugin_t *p){auto &s=self(p);if(!s.guiWindow)return false;ShowWindow(s.guiWindow,SW_SHOW);return SetTimer(s.guiWindow,1,50,nullptr)!=0;},
            [](const clap_plugin_t *p){auto &s=self(p);s.guiHideSeen=true;if(s.guiWindow){KillTimer(s.guiWindow,1);ShowWindow(s.guiWindow,SW_HIDE);}return true;}
        };
        if(!std::strcmp(id,CLAP_EXT_GUI))return &gui;
#endif
        static const clap_plugin_tail_t tail{[](const clap_plugin_t *p) -> uint32_t {return (renderPolicy&8388608) && self(p).processCount>=100 ? 336000 : 240000;}};
        if (!std::strcmp(id,CLAP_EXT_TAIL))return &tail;
        static const clap_plugin_latency_t latency{
            [](const clap_plugin_t *p) -> std::uint32_t {
#ifdef CW_WORKER_STATE_LATENCY_TEST
                return self(p).gain<.5?128:64; // Metadata-only fixture; no audio rendered after restore.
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
        plugin.desc = d;
        plugin.plugin_data = this;
        plugin.init = [](const clap_plugin_t *) { return true; };
        plugin.destroy = [](const clap_plugin_t *p) {
            auto &instance=self(p);
            auto *threads=static_cast<const clap_host_thread_check_t *>(instance.host->get_extension(instance.host,CLAP_EXT_THREAD_CHECK));
            if(threads && threads->is_main_thread(instance.host))++mainThreadDestructions;
            else ++wrongThreadDestructions;
            --liveInstances;
            delete &instance;
        };
        plugin.activate = [](const clap_plugin_t *p, double sr, std::uint32_t, std::uint32_t) {
            self(p).rate = sr;
            auto *latency = static_cast<const clap_host_latency_t *>(testHost->get_extension(testHost, CLAP_EXT_LATENCY));
            if (latency) latency->changed(testHost);
            return true;
        };
        plugin.deactivate = [](const clap_plugin_t *) {};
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
