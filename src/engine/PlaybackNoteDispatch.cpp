// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackNoteDispatch.h"
#include "engine/AudioEngine.h"
#include "instruments/sampler/SamplerTempo.h"
namespace cw {
void dispatchExpression(IInstrument &instrument,const PlaybackEvent &event){
    if(event.expression==1 && instrument.supportsPressure())instrument.setPlaybackExpression(event.id,1,event.expressionValue,event.expressionFrame==INT64_MIN?std::int64_t(event.frame):event.expressionFrame);
    if(event.expression==3)instrument.setNoteVolume(event.id,event.expressionValue);
    if(event.expression==2 && instrument.supportsBrightness())instrument.setPlaybackExpression(event.id,2,event.expressionValue,event.expressionFrame==INT64_MIN?std::int64_t(event.frame):event.expressionFrame);
}
void restoreExpressions(IInstrument &instrument,const PlaybackEvent &event){
    if(event.pressure>=0 && instrument.supportsPressure())instrument.setPlaybackExpression(event.id,1,event.pressure,event.pressureFrame==INT64_MIN?std::int64_t(event.frame):event.pressureFrame);
    if(event.volume>=0)instrument.setNoteVolume(event.id,event.volume);
    if(event.brightness>=0 && instrument.supportsBrightness())instrument.setPlaybackExpression(event.id,2,event.brightness,event.brightnessFrame==INT64_MIN?std::int64_t(event.frame):event.brightnessFrame);
}
bool restorePlaybackNote(IInstrument &instrument,const PlaybackEvent &event,std::uint64_t at,double rate,std::uint64_t iteration){
    if(event.inputMasterCents && event.pluginProgramReceiver && instrument.usesPreparedProgramReceivers() && !instrument.setPlaybackMasterPitch(event.midi,*event.inputMasterCents))return false;
    const auto history=event.historyAt(at,rate);
    auto identity=event.playback;identity.iteration=iteration;
    prepareSamplerPlaybackContext(instrument,event.id,identity,std::int64_t(at),history);
    bool started;
    if(event.pluginProgramReceiver && instrument.usesPreparedProgramReceivers())
        started=instrument.startMidiNoteInProgramReceiver(event.pluginProgramReceiver,event.id,event.hz,event.velocity,history,event.midi,event.mpeMember);
    else if(event.midiProgram)
        started=instrument.startMidiNoteWithProgram(event.id,event.hz,event.velocity,history,event.midi,*event.midiProgram);
    else{
        const MidiControlAddress output{event.midi.context,mpeInputNoteChannel(instrument,event.midi.channel,event.mpeMember)};
        if(history.seconds!=0 || history.frequencySeconds!=0 || history.sampleOffsetSeconds!=0)
            started=instrument.seekNoteWithMidi(event.id,event.hz,event.velocity,history,output);
        else if(event.fixedPitch)started=instrument.noteOnFixedPitch(event.id,event.hz,event.velocity,output);
        else started=instrument.noteOnWithMidi(event.id,event.hz,event.velocity,output);
    }
    if(started) {
        instrument.bindPlaybackVoice(event.id,identity);
        if(event.pan != 0.)instrument.setNotePan(event.id,event.pan);
    }
    return started;
}
}
