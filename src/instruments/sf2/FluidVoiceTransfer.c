/* Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: LGPL-2.1-or-later.
 * Internal FluidSynth 2.6.1 reconstruction primitive. Both synths must have
 * exclusive, stopped processing owners, identical SoundFont contents/config,
 * and drained output/event queues at a render-quantum boundary. This is not a
 * seek implementation: the worker must first replay the complete note history.
 * Destination voices are pre-created from the same preset/key/velocity.
 * No sample, channel, filter-table, callback or modulator pointer crosses owners.
 */
#include "fluid_synth.h"
#include "fluid_voice.h"
#include "fluid_rvoice_event.h"
#include "fluid_sfont.h"
#include <string.h>

#define CW_TRANSFER_VOICES 512

/* Exclusive owners, exhausted caches, drained control queues. Capacity must
   exist without stealing an unrelated voice. No receiver state is changed. */
FLUIDSYNTH_API int cw_fluid_empty_channel_capacity(fluid_synth_t *dst,int dc,fluid_synth_t *src,int sc,int original_layers)
{
    int i,needed=0,free_count=0;unsigned int id=0;
    if(!dst || !src || dst==src || original_layers<=0 || original_layers>CW_TRANSFER_VOICES ||
       dc<0 || dc>=dst->midi_channels || sc<0 || sc>=src->midi_channels ||
       dst->cores!=1 || src->cores!=1 || dst->sample_rate!=src->sample_rate || dst->gain!=src->gain ||
       dst->polyphony>CW_TRANSFER_VOICES || src->polyphony>CW_TRANSFER_VOICES ||
       dst->cur<dst->curmax || src->cur<src->curmax ||
       fluid_atomic_int_get(&dst->eventhandler->queue_stored) || fluid_atomic_int_get(&src->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(dst->eventhandler) || fluid_rvoice_eventhandler_dispatch_count(src->eventhandler))return FLUID_FAILED;
    for(i=0;i<src->polyphony;++i){fluid_voice_t *v=src->voice[i];
        if(!v->can_access_overflow_rvoice)return FLUID_FAILED;
        if(fluid_voice_is_playing(v) && v->chan==sc){
            if(needed && v->id!=id)return FLUID_FAILED;
            id=v->id;++needed;
        }
    }
    for(i=0;i<dst->polyphony;++i){fluid_voice_t *v=dst->voice[i];
        if(!v->can_access_overflow_rvoice)return FLUID_FAILED;
        if(fluid_voice_is_playing(v)){if(v->chan==dc)return FLUID_FAILED;}
        else if(v->can_access_rvoice)++free_count;
    }
    /* Layers that have already ended in the worker may still be allocated by
       the provisional note-on. Reserve its original full layer count. */
    return needed>0 && needed<=original_layers && original_layers<=free_count?FLUID_OK:FLUID_FAILED;
}

static int cw_sample_matches(const fluid_sample_t *a,const fluid_sample_t *b)
{
    return a && b && a->data && b->data &&
        !memcmp(a->name,b->name,sizeof(a->name)) &&
        a->source_start==b->source_start && a->source_end==b->source_end &&
        a->source_loopstart==b->source_loopstart && a->source_loopend==b->source_loopend &&
        a->start==b->start && a->end==b->end && a->loopstart==b->loopstart && a->loopend==b->loopend &&
        a->samplerate==b->samplerate && a->origpitch==b->origpitch &&
        a->pitchadj==b->pitchadj && a->sampletype==b->sampletype && !!a->data24==!!b->data24;
}

static int cw_modulators_match(const fluid_voice_t *a,const fluid_voice_t *b)
{
    int i;
    if(a->mod_count!=b->mod_count || a->mod_count<0 || a->mod_count>FLUID_NUM_MOD)return 0;
    for(i=0;i<a->mod_count;++i){const fluid_mod_t *x=a->mod+i,*y=b->mod+i;
        /* User callbacks/data may refer to a worker. Custom modulators need a
           separate adapter rather than copying pointers or assuming equality. */
        if(x->mapping_func || y->mapping_func || x->data || y->data ||
           x->dest!=y->dest || x->src1!=y->src1 || x->src2!=y->src2 ||
           x->flags1!=y->flags1 || x->flags2!=y->flags2 || x->trans!=y->trans || x->amount!=y->amount)return 0;
    }
    return 1;
}

static int cw_transfer_channel_voices(fluid_synth_t *destination,int dst_channel,
    fluid_synth_t *source,int src_channel,int fresh_subset)
{
    fluid_voice_t *src[CW_TRANSFER_VOICES],*dst[CW_TRANSFER_VOICES];
    unsigned char used[CW_TRANSFER_VOICES]={0};int pairs[CW_TRANSFER_VOICES];
    int i,j,ns=0,nd=0;
    if(!destination || !source || destination==source || src_channel<0 || dst_channel<0 ||
       src_channel>=source->midi_channels || dst_channel>=destination->midi_channels ||
       source->cores!=1 || destination->cores!=1 ||
       source->polyphony>CW_TRANSFER_VOICES || destination->polyphony>CW_TRANSFER_VOICES ||
       source->sample_rate!=destination->sample_rate || source->gain!=destination->gain ||
       source->audio_channels!=destination->audio_channels || source->effects_channels!=destination->effects_channels ||
       source->audio_groups!=destination->audio_groups || source->effects_groups!=destination->effects_groups ||
       source->cur<source->curmax || destination->cur<destination->curmax ||
       fluid_atomic_int_get(&source->eventhandler->queue_stored) ||
       fluid_atomic_int_get(&destination->eventhandler->queue_stored) ||
       fluid_rvoice_eventhandler_dispatch_count(source->eventhandler) ||
       fluid_rvoice_eventhandler_dispatch_count(destination->eventhandler))return FLUID_FAILED;
    for(i=0;i<source->polyphony;++i)if(fluid_voice_is_playing(source->voice[i]) && source->voice[i]->chan==src_channel){
        if(ns==CW_TRANSFER_VOICES)return FLUID_FAILED;src[ns++]=source->voice[i];
    }
    for(i=0;i<destination->polyphony;++i)if(fluid_voice_is_playing(destination->voice[i]) && destination->voice[i]->chan==dst_channel){
        if(nd==CW_TRANSFER_VOICES)return FLUID_FAILED;dst[nd++]=destination->voice[i];
    }
    if(!ns || ns>nd || (!fresh_subset && ns!=nd))return FLUID_FAILED;
    for(j=0;j<nd;++j){
        if(dst[j]->id!=dst[0]->id || !dst[j]->can_access_overflow_rvoice ||
           dst[j]->rvoice->dsp.sample!=dst[j]->sample ||
           dst[j]->key!=src[0]->key || dst[j]->vel!=src[0]->vel ||
           (fresh_subset && dst[j]->rvoice->envlfo.ticks!=0))return FLUID_FAILED;
    }
    /* Preflight every layer before touching a destination. One logical note per
       private channel; overlapping logical notes must use separate slots. */
    for(i=0;i<ns;++i){
        if(src[i]->id!=src[0]->id)return FLUID_FAILED;
        if(!src[i]->can_access_overflow_rvoice || src[i]->rvoice->dsp.sample!=src[i]->sample)return FLUID_FAILED;
        pairs[i]=-1;
        for(j=0;j<nd;++j)if(!used[j] && src[i]->key==dst[j]->key && src[i]->vel==dst[j]->vel &&
            src[i]->output_rate==dst[j]->output_rate && cw_sample_matches(src[i]->sample,dst[j]->sample) &&
            cw_modulators_match(src[i],dst[j])){pairs[i]=j;used[j]=1;break;}
        if(pairs[i]<0)return FLUID_FAILED;
    }
    /* Full validation is complete. Unmatched provisional layers correspond to
       source layers that have already ended. They have never rendered audio;
       finish only those layers through the upstream DSP event mechanism. */
    if(fresh_subset && ns<nd){
        for(j=0;j<nd;++j)if(!used[j])fluid_voice_off(dst[j]);
        fluid_rvoice_eventhandler_flush(destination->eventhandler);
        fluid_rvoice_eventhandler_dispatch_all(destination->eventhandler);
    }
    for(i=0;i<ns;++i){
        const fluid_voice_t *a=src[i];fluid_voice_t *b=dst[pairs[i]];
        fluid_sample_t *sample=b->rvoice->dsp.sample;
        fluid_iir_sincos_t *normal=b->rvoice->resonant_filter.sincos_table;
        fluid_iir_sincos_t *custom=b->rvoice->resonant_custom_filter.sincos_table;
        b->status=a->status;b->has_noteoff=a->has_noteoff;
        b->start_time=fluid_synth_get_ticks(destination)-(fluid_synth_get_ticks(source)-a->start_time);
        b->pitch=a->pitch;b->attenuation=a->attenuation;b->root_key=a->root_key;
        b->synth_gain=a->synth_gain;b->pan=a->pan;b->balance=a->balance;
        b->reverb_send=a->reverb_send;b->chorus_send=a->chorus_send;
        memcpy(b->gen,a->gen,sizeof(b->gen));
        b->rvoice->envlfo=a->rvoice->envlfo;
        b->rvoice->dsp=a->rvoice->dsp;b->rvoice->dsp.sample=sample;
        b->rvoice->resonant_filter=a->rvoice->resonant_filter;b->rvoice->resonant_filter.sincos_table=normal;
        b->rvoice->resonant_custom_filter=a->rvoice->resonant_custom_filter;b->rvoice->resonant_custom_filter.sincos_table=custom;
        b->rvoice->buffers=a->rvoice->buffers;
    }
    return FLUID_OK;
}

FLUIDSYNTH_API int cw_fluid_transfer_channel_voices(fluid_synth_t *destination,int dst_channel,
    fluid_synth_t *source,int src_channel)
{
    return cw_transfer_channel_voices(destination,dst_channel,source,src_channel,0);
}

/* Only for newly created, unrendered layers from the verified identical asset,
   original preset, key, velocity and sample-selection tuning. */
FLUIDSYNTH_API int cw_fluid_transfer_fresh_channel_voices(fluid_synth_t *destination,int dst_channel,
    fluid_synth_t *source,int src_channel)
{
    return cw_transfer_channel_voices(destination,dst_channel,source,src_channel,1);
}
