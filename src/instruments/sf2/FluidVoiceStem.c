/* Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: LGPL-2.1-or-later.
 * Compile the pinned upstream mixer once, retaining its original notices and
 * exact pan-ramp mixing routine. No vendor source is modified.
 */
#include "fluid_rvoice_mixer.c"
#include "fluid_voice.h"
#include "fluid_rvoice_event.h"
#include "fluid_chan.h"
#include <stdint.h>

/* Public render calls leave at most the final quantum partially consumed. */
FLUIDSYNTH_API int cw_fluid_cached_frames(fluid_synth_t *s)
{
    int remaining;
    if(!s || s->cores!=1)return -1;
    if(s->cur>=s->curmax)return 0;
    remaining=s->curmax-s->cur;
    return remaining<FLUID_BUFSIZE?remaining:-1;
}

/* Exclusive-owner synchronization at a boundary: no render/cache discard. */
FLUIDSYNTH_API int cw_fluid_flush_owner_events(fluid_synth_t *s)
{
    if(!s || s->cores != 1 || s->cur < s->curmax) return FLUID_FAILED;
    fluid_rvoice_eventhandler_flush(s->eventhandler);
    fluid_rvoice_eventhandler_dispatch_all(s->eventhandler);
    return FLUID_OK;
}
/* Preserve the explicit worker entry point used by existing preparation. */
FLUIDSYNTH_API int cw_fluid_flush_worker_events(fluid_synth_t *s)
{
    return cw_fluid_flush_owner_events(s);
}

/* Rollback-only: an exclusively owned, empty-cache private channel whose
   provisional voices have received all-sounds-off. Reclaim them through the
   upstream finished-voice mechanism without rendering/advancing other voices.
   This is not an arbitrary live-voice deletion API. */
FLUIDSYNTH_API int cw_fluid_reclaim_stopped_channel(fluid_synth_t *s, int channel)
{
    fluid_rvoice_t *selected[512];
    fluid_rvoice_mixer_t *mixer;
    int i,j,count=0,matched;
    if(!s || s->cores!=1 || s->polyphony>512 || channel<0 || channel>=s->midi_channels ||
       s->cur<s->curmax || s->public_api_count ||
       fluid_atomic_int_get(&s->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(s->eventhandler))return FLUID_FAILED;
    mixer=s->eventhandler->mixer;
    if(!mixer || mixer->buffers.finished_voice_count)return FLUID_FAILED;
    for(i=0;i<s->polyphony;++i){fluid_voice_t *v=s->voice[i];
        if(!fluid_voice_is_playing(v) || v->chan!=channel)continue;
        if(!v->can_access_overflow_rvoice || v->can_access_rvoice ||
           v->rvoice->envlfo.volenv.section!=FLUID_VOICE_ENVFINISHED ||
           v->rvoice->envlfo.modenv.section!=FLUID_VOICE_ENVFINISHED || count==512)return FLUID_FAILED;
        matched=0;for(j=0;j<mixer->active_voices;++j)if(mixer->rvoices[j]==v->rvoice)++matched;
        if(matched!=1)return FLUID_FAILED;
        selected[count++]=v->rvoice;
    }
    if(count>mixer->polyphony)return FLUID_FAILED;
    for(i=0;i<count;++i)fluid_finish_rvoice(&mixer->buffers,selected[i]);
    fluid_mixer_buffer_process_finished_voices(&mixer->buffers);
    /* API enter drains the finished queue, unlocks the native controls and
       releases their sample references using upstream ownership accounting. */
    fluid_synth_get_active_voice_count(s);
    return FLUID_OK;
}

typedef struct {
    fluid_synth_t *owner;
    int polyphony,count;
    struct {int index;fluid_rvoice_t *voice;fluid_rvoice_buffers_t buffers;} idle[512];
} cw_idle_buffers_snapshot_t;

FLUIDSYNTH_API size_t cw_fluid_idle_buffers_size(void)
{
    return sizeof(cw_idle_buffers_snapshot_t);
}

/* Native voice reset intentionally retains pan-ramp history. A failed import
   must put idle buffer ramps back, or reusing a rolled-back voice changes the
   attack of a later, unrelated note. Storage belongs to this synth only. */
FLUIDSYNTH_API int cw_fluid_capture_idle_buffers(fluid_synth_t *s,void *output,size_t bytes)
{
    cw_idle_buffers_snapshot_t snapshot;
    int i;
    if(!s || !output || bytes!=sizeof(snapshot) || s->cores!=1 || s->polyphony>512 ||
       s->cur<s->curmax || s->public_api_count ||
       fluid_atomic_int_get(&s->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(s->eventhandler))return FLUID_FAILED;
    memset(&snapshot,0,sizeof(snapshot));snapshot.owner=s;snapshot.polyphony=s->polyphony;
    for(i=0;i<s->polyphony;++i)if(_AVAILABLE(s->voice[i])){
        snapshot.idle[snapshot.count].index=i;
        snapshot.idle[snapshot.count].voice=s->voice[i]->rvoice;
        snapshot.idle[snapshot.count++].buffers=s->voice[i]->rvoice->buffers;
    }
    memcpy(output,&snapshot,sizeof(snapshot));return FLUID_OK;
}

FLUIDSYNTH_API int cw_fluid_restore_idle_buffers(fluid_synth_t *s,const void *input,size_t bytes)
{
    cw_idle_buffers_snapshot_t snapshot;
    int i;
    if(!s || !input || bytes!=sizeof(snapshot) || s->cores!=1 || s->cur<s->curmax || s->public_api_count ||
       fluid_atomic_int_get(&s->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(s->eventhandler))return FLUID_FAILED;
    memcpy(&snapshot,input,sizeof(snapshot));
    if(snapshot.owner!=s || snapshot.polyphony!=s->polyphony || snapshot.count<0 || snapshot.count>512)return FLUID_FAILED;
    for(i=0;i<snapshot.count;++i){const int n=snapshot.idle[i].index;
        if(n<0 || n>=s->polyphony || !_AVAILABLE(s->voice[n]) || s->voice[n]->rvoice!=snapshot.idle[i].voice)return FLUID_FAILED;
    }
    for(i=0;i<snapshot.count;++i)snapshot.idle[i].voice->buffers=snapshot.idle[i].buffers;
    return FLUID_OK;
}

/* A successful reconstruction can change which native pool indices are busy.
   Allocation uses the first available control voice; its retained mixing ramp
   therefore belongs to the *ordered free pool*, not to a musical note ID.
   Reconcile that scalar history with the complete worker replay. No active
   DSP state or pointer is copied. Return 1 for unequal free-pool populations
   (e.g. an unrelated preview voice or an unreclaimed provisional layer). */
FLUIDSYNTH_API int cw_fluid_align_idle_buffers(fluid_synth_t *dst,fluid_synth_t *src)
{
    fluid_rvoice_t *free_dst[512],*free_src[512];int i,nd=0,ns=0;
    if(!dst || !src || dst==src || dst->cores!=1 || src->cores!=1 ||
       dst->polyphony>512 || src->polyphony!=dst->polyphony ||
       dst->sample_rate!=src->sample_rate || dst->gain!=src->gain ||
       dst->audio_channels!=src->audio_channels || dst->audio_groups!=src->audio_groups ||
       dst->effects_channels!=src->effects_channels || dst->effects_groups!=src->effects_groups ||
       dst->cur<dst->curmax || src->cur<src->curmax || dst->public_api_count || src->public_api_count ||
       fluid_atomic_int_get(&dst->eventhandler->queue_stored) || fluid_atomic_int_get(&src->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(dst->eventhandler) || fluid_rvoice_eventhandler_dispatch_count(src->eventhandler))return FLUID_FAILED;
    for(i=0;i<dst->polyphony;++i){
        if(!dst->voice[i]->can_access_overflow_rvoice || !src->voice[i]->can_access_overflow_rvoice)return FLUID_FAILED;
        if(_AVAILABLE(dst->voice[i])){if(!dst->voice[i]->can_access_rvoice)return FLUID_FAILED;free_dst[nd++]=dst->voice[i]->rvoice;}
        if(_AVAILABLE(src->voice[i])){if(!src->voice[i]->can_access_rvoice)return FLUID_FAILED;free_src[ns++]=src->voice[i]->rvoice;}
    }
    if(nd!=ns)return 1;
    for(i=0;i<nd;++i)free_dst[i]->buffers=free_src[i]->buffers;
    return FLUID_OK;
}

/* Apply the same generator changes as the native MIDI API to private
 * copies. At most one update per destination is queued by each modulate call.
 * Queue storage is local to this preview and never reaches the live mixer. */
static void cw_modulate_preview(const fluid_voice_t *source, fluid_rvoice_t *copy,
                                const float *tuning, int pressure, int brightness, const uint16_t *controllers, size_t count)
{
    fluid_voice_t voice = *source;
    fluid_channel_t channel = *source->channel;
    fluid_rvoice_event_t events[4 * GEN_LAST];
    fluid_ringbuffer_t queue = {0};
    fluid_rvoice_eventhandler_t handler = {0};
    queue.array = (char *)events;
    queue.totalcount = (int)(sizeof(events) / sizeof(events[0]));
    queue.elementsize = sizeof(events[0]);
    handler.queue = &queue;
    voice.channel = &channel;
    voice.rvoice = copy;
    voice.eventhandler = &handler;
    for(size_t i = 0; i < count; ++i) {
        const int controller = controllers[i] >> 8;
        fluid_channel_set_cc(&channel, controller, controllers[i] & 0xff);
        fluid_voice_modulate(&voice, 1, controller);
        fluid_rvoice_eventhandler_flush(&handler);
        fluid_rvoice_eventhandler_dispatch_all(&handler);
    }
    if(tuning) {
        fluid_voice_set_param(&voice, GEN_COARSETUNE, tuning[0]);
        fluid_voice_set_param(&voice, GEN_FINETUNE, tuning[1]);
    }
    if(pressure >= 0) {
        fluid_channel_set_channel_pressure(&channel, pressure);
        fluid_voice_modulate(&voice, 0, FLUID_MOD_CHANNELPRESSURE);
        fluid_rvoice_eventhandler_flush(&handler);
        fluid_rvoice_eventhandler_dispatch_all(&handler);
    }
    if(brightness >= 0) {
        fluid_channel_set_cc(&channel, 74, brightness);
        fluid_voice_modulate(&voice, 1, 74);
    }
    fluid_rvoice_eventhandler_flush(&handler);
    fluid_rvoice_eventhandler_dispatch_all(&handler);
}

/* Dry stereo preview at an exhausted render-quantum boundary. The next
 * quantum is rendered on copied voices; source phase and cache are untouched.
 * Output is 64 interleaved stereo frames, copied only after full validation.
 * This is a private-channel stem, never a copy of the synth's aggregate cache.
 */
static int cw_preview_channel_quantum(fluid_synth_t *s, int channel,
                                      float *output, int frames, const float *tuning,
                                      int pressure, int brightness, const uint16_t *controllers, size_t controller_count)
{
    fluid_voice_t *selected[512];
    unsigned char scratch[3 * FLUID_BUFSIZE * sizeof(fluid_real_t) + 3 * FLUID_DEFAULT_ALIGNMENT];
    fluid_real_t *mono = fluid_align_ptr(scratch, FLUID_DEFAULT_ALIGNMENT);
    fluid_real_t *left = fluid_align_ptr(mono + FLUID_BUFSIZE, FLUID_DEFAULT_ALIGNMENT);
    fluid_real_t *right = fluid_align_ptr(left + FLUID_BUFSIZE, FLUID_DEFAULT_ALIGNMENT);
    fluid_real_t *dest[2] = {left, right};
    fluid_rvoice_mixer_t *mixer;
    int i, j, count = 0;
    unsigned int note_id = 0;
    if(!s || !output || frames != FLUID_BUFSIZE || channel < 0 || channel >= s->midi_channels ||
       s->cores != 1 || s->polyphony > 512 || s->cur < s->curmax ||
       s->audio_channels != 1 || s->audio_groups != 1 ||
       fluid_atomic_int_get(&s->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(s->eventhandler)) return FLUID_FAILED;
    mixer = s->eventhandler->mixer;
    if(mixer->with_reverb || mixer->with_chorus) return FLUID_FAILED;
#ifdef LADSPA
    if(mixer->ladspa_fx) return FLUID_FAILED;
#endif
#ifdef SIGNALSMITH_SUPPORT
    if(mixer->limiter) return FLUID_FAILED;
#endif
    for(i = 0; i < s->polyphony; ++i) {
        fluid_voice_t *v = s->voice[i];
        /* A stolen older voice can belong to a different channel from its
         * reused control voice. Reject all overflow rather than omit it. */
        if(!v->can_access_overflow_rvoice) return FLUID_FAILED;
        if(fluid_voice_is_playing(v) && v->chan == channel) {
            if(!v->can_access_overflow_rvoice || v->rvoice->dsp.sample != v->sample ||
               (count && v->id != note_id)) return FLUID_FAILED;
            note_id = v->id;
            selected[count++] = v;
        }
    }
    memset(left, 0, FLUID_BUFSIZE * sizeof(fluid_real_t));
    memset(right, 0, FLUID_BUFSIZE * sizeof(fluid_real_t));
    /* Match the native mixer's accumulation order, including stereo layers. */
    {
    int matched = 0;
    for(i = 0; i < mixer->active_voices; ++i) {
        for(j = 0; j < count; ++j) if(mixer->rvoices[i] == selected[j]->rvoice) {
            const fluid_voice_t *v = selected[j];
            fluid_rvoice_t copy = *v->rvoice;
            if(controller_count || pressure >= 0 || brightness >= 0) {
                cw_modulate_preview(v, &copy, tuning, pressure, brightness, controllers, controller_count);
            } else if(tuning) {
                /* Apply the same generator sum as fluid_voice_update_param
                 * on the copied render voice after a boundary pitch event. */
                const fluid_gen_t *coarse = &v->gen[GEN_COARSETUNE];
                const fluid_gen_t *fine = &v->gen[GEN_FINETUNE];
                const fluid_real_t coarse_value = (fluid_real_t)(coarse->val + coarse->mod + tuning[0]);
                const fluid_real_t fine_value = (fluid_real_t)(fine->val + fine->mod + tuning[1]);
                copy.dsp.pitch = fluid_voice_gen_value(v, GEN_PITCH) + 100.0f * coarse_value + fine_value;
            }
            int rendered = fluid_rvoice_write(&copy, mono);
            ++matched;
            if(rendered > 0)
                fluid_rvoice_buffers_mix(&copy.buffers, mono, 0, rendered, dest, 2);
            break;
        }
    }
    if(matched != count) return FLUID_FAILED;
    }
    for(i = 0; i < FLUID_BUFSIZE; ++i) {
        output[2*i] = (float)left[i];
        output[2*i+1] = (float)right[i];
    }
    return FLUID_OK;
}

FLUIDSYNTH_API int cw_fluid_preview_channel_quantum(fluid_synth_t *s, int channel,
                                                   float *output, int frames)
{
    return cw_preview_channel_quantum(s, channel, output, frames, NULL, -1, -1, NULL, 0);
}

FLUIDSYNTH_API int cw_fluid_preview_pitched_channel_quantum(fluid_synth_t *s, int channel,
                                                           float *output, int frames, float coarse, float fine)
{
    const float tuning[] = {coarse, fine};
    return cw_preview_channel_quantum(s, channel, output, frames, tuning, -1, -1, NULL, 0);
}

/* Copy only CCs handled as single-controller modulation on a sounding
 * voice. Bank, parameter selection, pedals and channel modes affect
 * ownership. CC74 is applied through the per-note expression override. */
FLUIDSYNTH_API int cw_fluid_is_preview_controller(unsigned int cc)
{
    return cc > 0 && cc < 96 && cc != 2 && cc != 6 && cc != 32 && cc != 37 && cc != 38 &&
           cc != 64 && cc != 65 && cc != 66 && cc != 68 && cc != 74 && cc != 84;
}

FLUIDSYNTH_API int cw_fluid_preview_controllers_quantum(fluid_synth_t *s, int channel,
    float *output, int frames, const float *tuning, const fluid_synth_t *controls, int shadow,
    int pressure, int brightness, const uint16_t *controllers, size_t count)
{
    if(!controls || shadow < 0 || shadow >= controls->midi_channels ||
       pressure < -2 || pressure > 127 || brightness < -2 || brightness > 127 ||
       count > 95 || (count && !controllers)) return FLUID_FAILED;
    for(size_t i = 0; i < count; ++i)
        if(!cw_fluid_is_preview_controller(controllers[i] >> 8) || (controllers[i] & 0xff) > 127)
            return FLUID_FAILED;
    if(pressure == -2) pressure = fluid_channel_get_channel_pressure(controls->channel[shadow]);
    if(brightness == -2) brightness = fluid_channel_get_cc(controls->channel[shadow], 74);
    return cw_preview_channel_quantum(s, channel, output, frames, tuning, pressure, brightness, controllers, count);
}

/* Keep the existing fixed mix entry point for previously built hosts. */
FLUIDSYNTH_API int cw_fluid_preview_mixed_channel_quantum(fluid_synth_t *s, int channel,
    float *output, int frames, const float *tuning, const fluid_synth_t *controls, int shadow,
    int pressure, int brightness, const int *mix)
{
    static const uint16_t numbers[] = {7, 10, 11};
    uint16_t controllers[3];
    size_t count = 0;
    if(mix) for(size_t i = 0; i < 3; ++i) {
        if(mix[i] < -1 || mix[i] > 127) return FLUID_FAILED;
        if(mix[i] >= 0) controllers[count++] = (uint16_t)((numbers[i] << 8) | mix[i]);
    }
    return cw_fluid_preview_controllers_quantum(s, channel, output, frames, tuning,
        controls, shadow, pressure, brightness, controllers, count);
}

/* Keep the existing expression-preview entry point for previously built hosts. */
FLUIDSYNTH_API int cw_fluid_preview_modulated_channel_quantum(fluid_synth_t *s, int channel,
    float *output, int frames, const float *tuning, const fluid_synth_t *controls, int shadow,
    int pressure, int brightness)
{
    return cw_fluid_preview_mixed_channel_quantum(s, channel, output, frames, tuning,
        controls, shadow, pressure, brightness, NULL);
}
