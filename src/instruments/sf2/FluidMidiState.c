/* Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: LGPL-2.1-or-later.
 * FluidSynth 2.6.1 local extension, linked into its replaceable shared library.
 * Reuse the upstream CC/RPN/NRPN interpreter; copy only pointer-free controller
 * state, never presets, tunings, synthesis voices or channel ownership.
 * Audio owner only. Plain write/copy require a silent destination; the explicit
 * retarget entry point also updates existing synthesis voices and commits events.
 */
#include "fluid_synth.h"
#include "fluid_settings.h"
#include "fluid_chan.h"
#include "fluid_voice.h"
#include "fluid_rvoice_event.h"
#include "fluid_rvoice.h"
#include "fluid_sfont.h"
#include <string.h>
#include <math.h>

/* Called only on private settings before new_fluid_synth(). The pinned
 * library registers a 96 kHz ceiling. The mixer sizes its delay lines from
 * that ceiling during construction, so set the range before allocating DSP.
 * Never retarget a running synth or change another instance's settings. */
FLUIDSYNTH_API int cw_fluid_set_initial_sample_rate(fluid_settings_t *settings,double rate)
{
    const char *key = "synth.sample-rate";
    double minimum, maximum, original, actual;
    if(!settings || !isfinite(rate) || rate > 384000.0 ||
       fluid_settings_getnum_range(settings,key,&minimum,&maximum) != FLUID_OK ||
       rate < minimum) return FLUID_FAILED;
    if(rate > maximum) {
        if(fluid_settings_getnum_default(settings,key,&original) != FLUID_OK ||
           fluid_settings_register_num(settings,key,original,minimum,rate,0) != FLUID_OK)
            return FLUID_FAILED;
    }
    if(fluid_settings_setnum(settings,key,rate) != FLUID_OK ||
       fluid_settings_getnum(settings,key,&actual) != FLUID_OK || actual != rate)
        return FLUID_FAILED;
    return FLUID_OK;
}

typedef struct {
    unsigned char cc[128],channel_pressure;
    float pitch_wheel_sensitivity,modulation_depth_range;
    short pitch_bend;
    unsigned int sostenuto_orderid;
    enum fluid_gen_type nrpn_select;
    char nrpn_active;
    fluid_real_t gen[GEN_LAST];
    enum fluid_gen_flags flags[GEN_LAST];
    fluid_real_t defaults[GEN_LAST];
} cw_fluid_midi_state;

FLUIDSYNTH_API size_t cw_fluid_midi_state_size(void) {return sizeof(cw_fluid_midi_state);}
FLUIDSYNTH_API int cw_fluid_state_cc(const void *data,size_t bytes,unsigned cc,int *value);
FLUIDSYNTH_API int cw_fluid_midi_state_valid(const void *data,size_t bytes) {
    cw_fluid_midi_state state;int i;
    if(!data || bytes!=sizeof(state))return FLUID_FAILED;
    memcpy(&state,data,sizeof(state));
    if(state.channel_pressure>127 || state.pitch_bend<0 || state.pitch_bend>16383 ||
       !isfinite(state.pitch_wheel_sensitivity) || !isfinite(state.modulation_depth_range))return FLUID_FAILED;
    for(i=0;i<GEN_LAST;++i)if(!isfinite(state.gen[i]) || !isfinite(state.defaults[i]) ||
       (state.flags[i]!=GEN_UNUSED && state.flags[i]!=GEN_SET))return FLUID_FAILED;
    /* FluidSynth uses 255 internally for an unset portamento-source key (CC84).
       It is a sentinel, not a malformed incoming MIDI value. */
    for(i=0;i<128;++i)if(state.cc[i]>127 && !(i==PORTAMENTO_CTRL && state.cc[i]==INVALID_NOTE))return FLUID_FAILED;
    /* Tuning table ownership is deliberately outside this snapshot. RPN 3/4
       must never be restored and later activated by a Data Entry callback. */
    if(!state.nrpn_active && state.cc[101]==0 && (state.cc[100]==3 || state.cc[100]==4))return FLUID_FAILED;
    return FLUID_OK;
}
FLUIDSYNTH_API int cw_fluid_state_cc(const void *data,size_t bytes,unsigned cc,int *value) {
    cw_fluid_midi_state state;
    if(cc>=128 || !value || cw_fluid_midi_state_valid(data,bytes)!=FLUID_OK)return FLUID_FAILED;
    memcpy(&state,data,sizeof(state));*value=state.cc[cc];return FLUID_OK;
}
FLUIDSYNTH_API int cw_fluid_read_midi_state(fluid_synth_t *s,int channel,void *data,size_t bytes) {
    cw_fluid_midi_state state={0};int i;fluid_channel_t *c;
    if(!s || channel<0 || channel>=s->midi_channels || !data || bytes!=sizeof(state))return FLUID_FAILED;
    c=s->channel[channel];memcpy(state.cc,c->cc,sizeof(state.cc));
    state.channel_pressure=c->channel_pressure;state.pitch_bend=c->pitch_bend;
    state.pitch_wheel_sensitivity=c->pitch_wheel_sensitivity;state.modulation_depth_range=c->modulation_depth_range;
    state.sostenuto_orderid=c->sostenuto_orderid;state.nrpn_select=c->nrpn_select;state.nrpn_active=c->nrpn_active;
    memcpy(state.gen,c->gen,sizeof(state.gen));
    for(i=0;i<GEN_LAST;++i){state.flags[i]=c->override_gen_default[i].flags;state.defaults[i]=c->override_gen_default[i].val;}
    memcpy(data,&state,sizeof(state));return FLUID_OK;
}
FLUIDSYNTH_API int cw_fluid_write_midi_state(fluid_synth_t *s,int channel,const void *data,size_t bytes) {
    cw_fluid_midi_state state;int i;fluid_channel_t *c;
    if(!s || channel<0 || channel>=s->midi_channels || cw_fluid_midi_state_valid(data,bytes)!=FLUID_OK)return FLUID_FAILED;
    memcpy(&state,data,sizeof(state));c=s->channel[channel];fluid_channel_init_ctrl(c,0);
    memcpy(c->cc,state.cc,sizeof(c->cc));c->channel_pressure=state.channel_pressure;c->pitch_bend=state.pitch_bend;
    c->pitch_wheel_sensitivity=state.pitch_wheel_sensitivity;c->modulation_depth_range=state.modulation_depth_range;
    // New notes must not be captured by an earlier sostenuto press.
    c->sostenuto_orderid=s->noteid;c->nrpn_select=state.nrpn_select;c->nrpn_active=state.nrpn_active;
    memcpy(c->gen,state.gen,sizeof(c->gen));
    for(i=0;i<GEN_LAST;++i){c->override_gen_default[i].flags=state.flags[i];c->override_gen_default[i].val=state.defaults[i];}
    return FLUID_OK;
}
FLUIDSYNTH_API int cw_fluid_copy_midi_state(fluid_synth_t *s,int destination,int source) {
    cw_fluid_midi_state state;
    if(cw_fluid_read_midi_state(s,source,&state,sizeof(state))!=FLUID_OK)return FLUID_FAILED;
    return cw_fluid_write_midi_state(s,destination,&state,sizeof(state));
}

/* Owner-local preparation for silent shadow channels. Presets are looked up
   while staging, never loaded/allocated during commit. The Sf2Instrument
   default loader keeps its immutable preset list and all samples resident. */
typedef struct {
    fluid_synth_t *owner;
    fluid_preset_t *preset;
    int channel,sfont,pending,program;
    cw_fluid_midi_state state;
} cw_prepared_shadow;

FLUIDSYNTH_API size_t cw_fluid_prepared_shadow_size(void) {return sizeof(cw_prepared_shadow);}

FLUIDSYNTH_API int cw_fluid_prepare_shadow(fluid_synth_t *s,int channel,int sfont,
    int bank,int program,int pending,const void *data,size_t bytes,void *output,size_t capacity)
{
    cw_prepared_shadow prepared;fluid_sfont_t *font;int i;
    if(!s || !output || capacity!=sizeof(prepared) || s->cores!=1 || s->cur<s->curmax ||
       channel<128 || channel>=s->midi_channels || bank<0 || bank>16383 ||
       program<0 || program>127 || pending<0 || pending>16383 || s->public_api_count ||
       fluid_atomic_int_get(&s->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(s->eventhandler) ||
       cw_fluid_midi_state_valid(data,bytes)!=FLUID_OK)return FLUID_FAILED;
    for(i=0;i<s->polyphony;++i)if(fluid_voice_is_playing(s->voice[i]) && s->voice[i]->chan==channel)return FLUID_FAILED;
    font=fluid_synth_get_sfont_by_id(s,sfont);if(!font)return FLUID_FAILED;
    memset(&prepared,0,sizeof(prepared));prepared.preset=fluid_sfont_get_preset(font,bank,program);
    if(!prepared.preset)return FLUID_FAILED;
    prepared.owner=s;prepared.channel=channel;prepared.sfont=sfont;prepared.pending=pending;prepared.program=program;
    memcpy(&prepared.state,data,bytes);memcpy(output,&prepared,sizeof(prepared));return FLUID_OK;
}

/* Same exclusive owner, unchanged font/channel configuration since prepare.
   Only resident shadow preset ownership and pointer-free controller data are
   changed. No synthesis voice, event, allocation or sample loading is involved. */
FLUIDSYNTH_API int cw_fluid_commit_shadow(fluid_synth_t *s,const void *data,size_t bytes)
{
    cw_prepared_shadow prepared;fluid_channel_t *channel;
    if(!s || !data || bytes!=sizeof(prepared))return FLUID_FAILED;
    memcpy(&prepared,data,sizeof(prepared));
    if(prepared.owner!=s || prepared.channel<128 || prepared.channel>=s->midi_channels || !prepared.preset)return FLUID_FAILED;
    channel=s->channel[prepared.channel];
    fluid_channel_set_sfont_bank_prog(channel,prepared.sfont,prepared.pending,prepared.program);
    fluid_channel_set_preset(channel,prepared.preset);
    return cw_fluid_write_midi_state(s,prepared.channel,&prepared.state,sizeof(prepared.state));
}
/* Non-mutating equality for already prepared controller contexts. Sostenuto
   allocation order is owner-local; the host stores actual per-note holds. */
FLUIDSYNTH_API int cw_fluid_same_channel_state(fluid_synth_t *a,int ca,fluid_synth_t *b,int cb) {
    cw_fluid_midi_state x,y;
    if(cw_fluid_read_midi_state(a,ca,&x,sizeof(x))!=FLUID_OK ||
       cw_fluid_read_midi_state(b,cb,&y,sizeof(y))!=FLUID_OK)return FLUID_FAILED;
    x.sostenuto_orderid=y.sostenuto_orderid=0;
    return memcmp(&x,&y,sizeof(x))==0?FLUID_OK:FLUID_FAILED;
}
FLUIDSYNTH_API int cw_fluid_channel_matches_state(fluid_synth_t *s,int channel,const void *data,size_t bytes) {
    cw_fluid_midi_state x,y;
    if(cw_fluid_midi_state_valid(data,bytes)!=FLUID_OK ||
       cw_fluid_read_midi_state(s,channel,&x,sizeof(x))!=FLUID_OK)return FLUID_FAILED;
    memcpy(&y,data,sizeof(y));x.sostenuto_orderid=y.sostenuto_orderid=0;
    return memcmp(&x,&y,sizeof(x))==0?FLUID_OK:FLUID_FAILED;
}
FLUIDSYNTH_API int cw_fluid_reset_midi_state(fluid_synth_t *s,int channel) {
    fluid_channel_t *c;
    if(!s || channel<0 || channel>=s->midi_channels)return FLUID_FAILED;
    c=s->channel[channel];fluid_channel_init_ctrl(c,0);c->nrpn_select=0;c->nrpn_active=0;c->sostenuto_orderid=s->noteid;
    return FLUID_OK;
}

/* A recording seam keeps release voices and the already rendered cache.
   Only voices the audio owner can reuse may lose their previous gain ramp. */
FLUIDSYNTH_API void cw_fluid_reset_idle_voice_gains(fluid_synth_t *s) {
    fluid_synth_get_active_voice_count(s); /* Retire any completed native voices. */
    for(int i=0;i<s->polyphony;++i){
        fluid_voice_t *voice=s->voice[i];
        if(!_AVAILABLE(voice))continue;
        fluid_rvoice_t *buffers[]={voice->rvoice,voice->overflow_rvoice};
        const int accessible[]={voice->can_access_rvoice,voice->can_access_overflow_rvoice};
        for(int j=0;j<2;++j)if(accessible[j])
            for(unsigned k=0;k<buffers[j]->buffers.count;++k)
                buffers[j]->buffers.bufs[k].current_amp=0;
    }
}

/* Transport reset only: discard already rendered samples after all-sounds-off.
   Do not use while retargeting active playback; its buffered audio is preserved. */
FLUIDSYNTH_API int cw_fluid_reset_transport_audio(fluid_synth_t *s) {
    float left[FLUID_BUFSIZE],right[FLUID_BUFSIZE];
    if(!s)return FLUID_FAILED;
    s->cur=s->curmax;
    /* Complete queued voice-off events before a same-key restart can send a
       note-off to those stale control voices. No sounding voice may be retained
       by the caller: this is exclusively the all-sounds-off transport path. */
    if(fluid_synth_write_float(s,FLUID_BUFSIZE,left,0,1,right,0,1)!=FLUID_OK)return FLUID_FAILED;
    s->cur=s->curmax;
    /* Drain the finished queue before touching idle render voices. Upstream
       reset retains each output's current gain for the next 64-frame ramp.
       A transport restart must not inherit that gain from the old timeline. */
    if(fluid_synth_get_active_voice_count(s)!=0)return FLUID_FAILED;
    for(int i=0;i<s->polyphony;++i){
        fluid_voice_t *v=s->voice[i];
        fluid_rvoice_t *voices[]={v->rvoice,v->overflow_rvoice};
        for(int j=0;j<2;++j)for(unsigned k=0;k<voices[j]->buffers.count;++k)
            voices[j]->buffers.bufs[k].current_amp=0;
    }
    /* Discard wet audio on hard resets too. The drain block advances the
       chorus LFO, which clearing the delay alone does not reset. Reapply
       the existing speed without locking the settings registry. */
    if(s->with_reverb && fluid_synth_reset_reverb(s)!=FLUID_OK)return FLUID_FAILED;
    if(s->with_chorus){
        if(fluid_synth_reset_chorus(s)!=FLUID_OK ||
           fluid_synth_set_chorus_full(s,-1,FLUID_CHORUS_SET_SPEED,s->chorus_param)!=FLUID_OK)
            return FLUID_FAILED;
        fluid_rvoice_eventhandler_flush(s->eventhandler);
    }
    return FLUID_OK;
}

/* Audio owner only. Unlike write_midi_state, this applies controller state to
 * existing voices without releasing/restarting them or changing their presets.
 * Gate/pedal decisions remain with the host. Tuning offsets and optional note
 * expression are supplied separately from the shadow controller snapshot.
 */
FLUIDSYNTH_API int cw_fluid_retarget_midi_state(fluid_synth_t *s,int channel,
    const void *data,size_t bytes,float coarse,float fine,int pressure,int brightness) {
    cw_fluid_midi_state state;fluid_channel_t *c;fluid_real_t old[GEN_LAST];int i,j;
    if(!s || channel<0 || channel>=s->midi_channels || !isfinite(coarse) || !isfinite(fine) ||
       pressure < -1 || pressure>127 || brightness < -1 || brightness>127 ||
       cw_fluid_midi_state_valid(data,bytes)!=FLUID_OK)return FLUID_FAILED;
    memcpy(&state,data,sizeof(state));
    state.gen[GEN_COARSETUNE]+=coarse;state.gen[GEN_FINETUNE]+=fine;
    if(!isfinite(state.gen[GEN_COARSETUNE]) || !isfinite(state.gen[GEN_FINETUNE]))return FLUID_FAILED;
    if(pressure>=0)state.channel_pressure=(unsigned char)pressure;
    if(brightness>=0)state.cc[74]=(unsigned char)brightness;
    state.cc[64]=state.cc[66]=0;
    c=s->channel[channel];memcpy(old,c->gen,sizeof(old));
    if(cw_fluid_write_midi_state(s,channel,&state,sizeof(state))!=FLUID_OK)return FLUID_FAILED;
    for(i=0;i<s->polyphony;++i){fluid_voice_t *v=s->voice[i];
        if(fluid_voice_is_playing(v) && fluid_voice_get_channel(v)==channel){
            for(j=0;j<GEN_LAST;++j)if(old[j]!=state.gen[j])fluid_voice_set_param(v,j,state.gen[j]);
            fluid_voice_modulate_all(v);
        }
    }
    /* Public synth APIs commit their DSP events at API exit. This audio-owner
       extension bypasses that wrapper, so commit explicitly: otherwise the last
       updated voice waits for an unrelated public call before becoming audible. */
    fluid_rvoice_eventhandler_flush(s->eventhandler);
    return FLUID_OK;
}
