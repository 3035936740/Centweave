// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/RasterSettings.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
namespace cw {
namespace {
constexpr int extendedVolumeStateVersion=5;
constexpr int expandedParametersStateVersion=6;
}
RasterToneBank defaultRasterToneBank(){
    RasterToneBank bank;
    for(auto &tone:bank){for(int i=0;i<64;++i)tone.waveform[i]=i<16?i/16.f:i<48?(32-i)/16.f:(i-64)/16.f;tone.volume.fill(1);}
    return bank;
}
static int integer(const nlohmann::json &j){
    if(!j.is_number_integer() || j.get<double>()<std::numeric_limits<int>::min() || j.get<double>()>std::numeric_limits<int>::max())throw std::invalid_argument("RasterTone parameter must be an integer");return j.get<int>();
}
static nlohmann::json toneJson(const RasterCustomTone &t){return {{"waveform",t.waveform},{"pitch",t.pitch},{"volume",t.volume},{"waveformType",t.waveformType},{"amplitude",t.amplitude},{"effect",t.effect},{"pitchSpeed",t.pitchSpeed},{"pitchDepth",t.pitchDepth},{"pitchOneShot",t.pitchOneShot},{"volumeSpeed",t.volumeSpeed},{"volumeDepth",t.volumeDepth},{"volumeOneShot",t.volumeOneShot},{"volumeCurveType",t.volumeCurveType}};}

bool usesExpandedRasterParameters(const RasterSettings &s) noexcept {
    using Settings = RasterSettings;
    using Tone = RasterCustomTone;
    if (s.internalRate > Settings::previousMaxRate || s.gain > Settings::previousMaxGain ||
        s.bars > Settings::previousMaxBars || s.volume > Settings::previousMaxVolume ||
        s.expression > Settings::nativeMaxExpression || s.customVolume != Settings::defaultVolume ||
        s.pan != std::trunc(s.pan)) return true;
    return s.customTones && std::ranges::any_of(*s.customTones, [](const Tone &tone) {
        return tone.amplitude > Tone::nativeMaxAmplitude ||
               tone.pitchSpeed > Tone::nativeMaxTableSpeed || tone.volumeSpeed > Tone::nativeMaxTableSpeed ||
               tone.pitchDepth > Tone::nativeMaxTableDepth || tone.volumeDepth > Tone::nativeMaxTableDepth;
    });
}

void validateRasterSettings(const RasterSettings &s){
    using Settings = RasterSettings;
    using Tone = RasterCustomTone;
    if (!std::isfinite(s.internalRate) || s.internalRate < 8000 || s.internalRate > Settings::maxRate ||
        !std::isfinite(s.gain) || s.gain < 0 || s.gain > Settings::maxGain ||
        !std::isfinite(s.bars) || s.bars < 1./256 || s.bars > Settings::maxBars ||
        (s.bits != 8 && s.bits != 16 && s.bits != 32 && s.bits != 64) ||
        s.extension < -1 || s.extension > 2 || s.volume < 0 || s.volume > Settings::maxVolume ||
        s.customVolume < 0 || s.customVolume > Settings::maxVolume || s.effect < 0 || s.effect > 15 ||
        s.expression < 0 || s.expression > Settings::maxExpression ||
        !std::isfinite(s.pan) || (s.pan != 0 && (s.pan < 1 || s.pan > Settings::nativeMaxPan)) ||
        s.envelope < 0 || s.envelope > 15)
        throw std::invalid_argument("Invalid RasterTone parameters");
    if(s.intervalDivisions<0 || s.intervalDivisions>93)throw std::invalid_argument("Invalid RasterTone interval tuning");
    if(s.namedPreset!= -1 && !((s.namedPreset>=0 && s.namedPreset<=74) || (s.namedPreset>=120 && s.namedPreset<=123)))throw std::invalid_argument("Invalid RasterTone named preset");
    if(s.sequence){if(s.namedPreset>=0)throw std::invalid_argument("RasterTone sequence cannot also select an instrument preset");const auto &q=*s.sequence;
        if(q.name.empty() || q.name.size()>256 || q.name.find('\0')!=q.name.npos || q.sourceId<0 || q.rootNote<0 || q.rootNote>127 || q.lengthTicks<2 || q.lengthTicks>131074 || !std::isfinite(q.secondsPerTick) || q.secondsPerTick<.002 || q.secondsPerTick>2 || q.events.empty() || q.events.size()>4096)throw std::invalid_argument("Invalid RasterTone sequence");
        int last=-1;for(const auto &e:q.events){if(e.tick<last || e.tick<0 || e.tick>=q.lengthTicks || e.tick>131072 || e.lane<0 || e.lane>15 || e.note<0 || e.note>127 || e.tone<0 || e.tone>18 || (e.tone>=15 && !s.customTones) || e.volume<0 || e.volume>7 || e.effect<0 || e.effect>15 || e.expression<0 || e.expression>15 || e.pan<0 || e.pan>15 || e.envelope<0 || e.envelope>15)throw std::invalid_argument("Invalid RasterTone sequence event");last=e.tick;}
    }
    if(s.customTones)for(const auto &t:*s.customTones){
        auto bounded=[](const auto &values,float low,float high){for(float v:values)if(!std::isfinite(v) || v<low || v>high)throw std::invalid_argument("Invalid RasterTone table");};
        bounded(t.waveform,-1,1);bounded(t.pitch,-1,1);bounded(t.volume,0,1);
        if (t.waveformType < 0 || t.waveformType > 1 || t.amplitude < 1 || t.amplitude > Tone::maxAmplitude ||
            t.effect < 0 || t.effect > 15 || t.pitchSpeed < 1 || t.pitchSpeed > Tone::maxTableSpeed ||
            t.pitchDepth < 1 || t.pitchDepth > Tone::maxTableDepth || t.volumeSpeed < 1 ||
            t.volumeSpeed > Tone::maxTableSpeed || t.volumeDepth < 1 || t.volumeDepth > Tone::maxTableDepth ||
            t.volumeCurveType < 0 || t.volumeCurveType > 1)
            throw std::invalid_argument("Invalid RasterTone table parameters");
    }
}
RasterSettings readRasterSettings(const std::string &text){
    RasterSettings s;if(text.empty())return s;
    if(text.size()>1024*1024)throw std::invalid_argument("RasterTone state exceeds size limit");
    try{
        const auto j=nlohmann::json::parse(text);
        if(!j.is_object() || j.at("type")!="Centweave.RasterTone")throw std::invalid_argument("Unsupported RasterTone state");
        const int version=integer(j.at("version"));
        if(version<1 || version>expandedParametersStateVersion)throw std::invalid_argument("Unsupported RasterTone state");
        const auto expected=nlohmann::json::parse(writeRasterSettings(s));
        for(auto it=j.begin();it!=j.end();++it){const auto &key=it.key();if(expected.contains(key) || (version>=2 && key=="customTones") || (version>=3 && (key=="namedPreset" || key=="sequence")) || (version>=4 && key=="intervalDivisions") || (version>=expandedParametersStateVersion && key=="customVolume"))continue;throw std::invalid_argument("Unknown RasterTone parameter");}
        s.internalRate=j.at("internalRate").get<double>();s.gain=j.at("gain").get<double>();s.bars=j.at("bars").get<double>();
        auto readInt=[&](const char *key){return integer(j.at(key));};
        s.bits=readInt("bits");s.extension=readInt("extension");s.volume=readInt("volume");s.effect=readInt("effect");s.expression=readInt("expression");s.envelope=readInt("envelope");
        if (version >= expandedParametersStateVersion) {
            s.pan = j.at("pan").get<double>();
            s.customVolume = readInt("customVolume");
        } else s.pan = readInt("pan");
        if(version<extendedVolumeStateVersion && s.volume>RasterSettings::nativeMaxVolume)
            throw std::invalid_argument("Invalid RasterTone parameters");
        s.smoothing=j.at("smoothing").get<bool>();s.followTempo=j.at("followTempo").get<bool>();if(version==2 || j.contains("customTones")){
            const auto &bank=j.at("customTones");if(!bank.is_array() || bank.size()!=4)throw std::invalid_argument("RasterTone requires four custom tone slots");
            s.customTones=defaultRasterToneBank();
            for(unsigned slot=0;slot<4;++slot){const auto &value=bank[slot];auto &t=(*s.customTones)[slot];
                if(!value.is_object() || value.size()!=toneJson(t).size())throw std::invalid_argument("Invalid RasterTone table fields");
                auto table=[&](const char *key,auto &out){const auto &a=value.at(key);if(!a.is_array() || a.size()!=out.size())throw std::invalid_argument("Invalid RasterTone table size");for(unsigned i=0;i<out.size();++i){if(!a[i].is_number())throw std::invalid_argument("Invalid RasterTone table value");out[i]=a[i].get<float>();}};
                table("waveform",t.waveform);table("pitch",t.pitch);table("volume",t.volume);
                t.waveformType=integer(value.at("waveformType"));t.amplitude=integer(value.at("amplitude"));t.effect=integer(value.at("effect"));t.pitchSpeed=integer(value.at("pitchSpeed"));t.pitchDepth=integer(value.at("pitchDepth"));t.volumeSpeed=integer(value.at("volumeSpeed"));t.volumeDepth=integer(value.at("volumeDepth"));t.volumeCurveType=integer(value.at("volumeCurveType"));t.pitchOneShot=value.at("pitchOneShot").get<bool>();t.volumeOneShot=value.at("volumeOneShot").get<bool>();
            }
        }
        if(version>=3){s.namedPreset=integer(j.at("namedPreset"));const auto &q=j.at("sequence");if(!q.is_null()){
            if(!q.is_object() || q.size()!=6 || !q.at("events").is_array() || q.at("events").empty() || q.at("events").size()>4096)throw std::invalid_argument("Invalid RasterTone sequence state");
            RasterSequence seq;seq.name=q.at("name").get<std::string>();seq.sourceId=integer(q.at("sourceId"));seq.rootNote=integer(q.at("rootNote"));seq.lengthTicks=integer(q.at("lengthTicks"));seq.secondsPerTick=q.at("secondsPerTick").get<double>();
            for(const auto &row:q.at("events")){if(!row.is_array() || row.size()!=9)throw std::invalid_argument("Invalid RasterTone sequence row");seq.events.push_back({integer(row[0]),integer(row[1]),integer(row[2]),integer(row[3]),integer(row[4]),integer(row[5]),integer(row[6]),integer(row[7]),integer(row[8])});}s.sequence=std::move(seq);
        }}
        if(version>=4)s.intervalDivisions=integer(j.at("intervalDivisions"));
        validateRasterSettings(s);
        if (version < expandedParametersStateVersion && usesExpandedRasterParameters(s))
            throw std::invalid_argument("Invalid RasterTone parameters");
        return s;
    }catch(const nlohmann::json::exception &){throw std::invalid_argument("Invalid RasterTone state");}
}
std::string writeRasterSettings(const RasterSettings &s){
    validateRasterSettings(s);
    int version=1;
    if(s.customTones)version=2;
    if(s.sequence || s.namedPreset>=0)version=3;
    if(s.intervalDivisions!=12)version=4;
    if(s.volume>RasterSettings::nativeMaxVolume)version=extendedVolumeStateVersion;
    if (usesExpandedRasterParameters(s)) version = expandedParametersStateVersion;
    auto j=nlohmann::json{{"type","Centweave.RasterTone"},{"version",version},{"internalRate",s.internalRate},{"gain",s.gain},{"bars",s.bars},{"bits",s.bits},{"extension",s.extension},{"volume",s.volume},{"effect",s.effect},{"expression",s.expression},{"pan",version >= expandedParametersStateVersion ? nlohmann::json(s.pan) : nlohmann::json(int(s.pan))},{"envelope",s.envelope},{"smoothing",s.smoothing},{"followTempo",s.followTempo}};
    if(s.customTones){j["customTones"]=nlohmann::json::array();for(const auto &tone:*s.customTones)j["customTones"].push_back(toneJson(tone));}
    if(version>=3){j["namedPreset"]=s.namedPreset;j["sequence"]=nullptr;if(s.sequence){const auto &q=*s.sequence;nlohmann::json events=nlohmann::json::array();for(const auto &e:q.events)events.push_back({e.tick,e.lane,e.note,e.tone,e.volume,e.effect,e.expression,e.pan,e.envelope});j["sequence"]={{"name",q.name},{"sourceId",q.sourceId},{"rootNote",q.rootNote},{"lengthTicks",q.lengthTicks},{"secondsPerTick",q.secondsPerTick},{"events",std::move(events)}};}}
    if(version>=4)j["intervalDivisions"]=s.intervalDivisions;
    if (version >= expandedParametersStateVersion) j["customVolume"] = s.customVolume;
    return j.dump();
}
}
