// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Built-in oscillator presets use stable IDs in project files.
#include "core/RasterPresets.h"
#include "core/Paths.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <set>
#include <stdexcept>
namespace cw { namespace {
struct InstrumentDef {int id;const char *name;char tone;int volume;char effect;};
constexpr InstrumentDef instruments[] = {
    {0,"PULSE WAVE",'P',4,'N'},{1,"TRIANGLE WAVE",'T',3,'N'},{2,"SQUARE WAVE",'S',4,'N'},
    {3,"NOISE",'N',4,'N'},{4,"PIANO LIKE",'P',5,'F'},{5,"XYLOPHONE LIKE",'T',3,'F'},
    {6,"ICE",'S',5,'F'},{7,"DRUM LIKE",'N',4,'F'},{8,"STRINGS LIKE",'P',4,'V'},
    {9,"VOCAL LIKE",'T',3,'V'},{10,"UFO",'S',5,'V'},{11,"NOISE VIBRATO (LEGACY)",'N',4,'V'},
    {12,"SLIDE PULSE",'P',4,'S'},{13,"SLIDE TRIANGLE",'T',3,'S'},{14,"SLIDE SQUARE",'S',4,'S'},
    {15,"SLIDE NOISE",'N',4,'S'},{16,"SAWTOOTH WAVE",'A',4,'N'},{17,"SYNTH PIANO",'A',5,'F'},
    {18,"BRASS LIKE",'A',4,'V'},{19,"SLIDE SAWTOOTH",'A',4,'S'},{20,"SINE WAVE",'I',3,'N'},
    {21,"ORGEL LIKE",'I',3,'F'},{22,"GHOST",'I',3,'V'},{23,"SLIDE SINE",'I',3,'S'},
    {24,"FISH",'S',4,'I'},{25,"FLUTE LIKE",'T',3,'I'},{26,"SLOW STRING LIKE",'P',4,'I'},
    {27,"SAXOPHONE LIKE",'A',4,'I'},{28,"OCARINA LIKE",'I',3,'I'},{29,"SEASHORE LIKE",'N',4,'I'},
    {30,"STOMP",'T',4,'D'},{31,"TWIN STOMP",'T',3,'T'},{32,"TWIN DRUM",'N',4,'W'},
    {33,"PUNCH",'N',4,'H'},{34,"ORCHESTRA HIT",'P',5,'O'},{35,"SHORT FREQ NOISE",'F',4,'N'},
    {36,"HAMMER",'F',4,'F'},{37,"ROBOT",'F',4,'I'},{38,"SLIDE S-FREQ NOISE",'F',4,'S'},
    {39,"12.5% PULSE",'U',4,'N'},{40,"LO-FI PIANO",'U',4,'F'},{41,"FIDDLE",'U',4,'I'},
    {42,"SLIDE 12.5% PULSE",'U',4,'S'},{43,"DOG",'P',4,'D'},{44,"12.5% DROP (LEGACY)",'U',4,'D'},
    {45,"ROBO STOMP",'S',4,'D'},{46,"PULSE BRASS",'U',4,'V'},{47,"LOW-RESO TRIANGLE",'L',4,'N'},
    {48,"LOW-RESO XYLOPHONE",'L',4,'F'},{49,"LOW-RESO VOCAL",'L',4,'V'},{50,"SLIDE L-TRIANGLE",'L',4,'S'},
    {51,"LOW-RESO FLUTE",'L',4,'I'},{52,"TILTED SAWTOOTH",'D',4,'N'},{53,"ORGAN LIKE WAVE",'O',4,'N'},
    {54,"PHASER TRIANGLE",'H',4,'N'},{55,"BANJO LIKE",'D',4,'F'},{56,"BELL LIKE",'O',4,'F'},
    {57,"STAR",'H',4,'F'},{58,"OBOE LIKE",'D',4,'V'},{59,"OPERA CHOIR LIKE",'O',4,'V'},
    {60,"COUNTRY HOME",'D',4,'I'},{61,"ACCORDION LIKE",'O',4,'I'},{62,"PLANET",'H',4,'I'},
    {63,"BUBBLE",'L',3,'H'},{64,"SLIDE ORGAN LIKE",'O',4,'S'},{65,"SLIDE TILTED SAW",'D',4,'S'},
    {66,"ALIEN",'L',4,'-'},{67,"MELODIC TOM",'T',4,'-'},{68,"FAST ARP.SQUARE",'S',4,'A'},
    {69,"FAST ARP.PULSE",'P',4,'A'},{70,"FAST ARP.12.5% PULSE",'U',4,'A'},
    {71,"FAST ARP.L-TRIANGLE",'L',3,'A'},{72,"FAST ARP.SINE",'I',3,'A'},
    {73,"FAST ARP.TILTED SAW",'D',4,'A'},{74,"FAST ARP.NOISE",'N',4,'A'},
    {120,"EDIT TONE-A",'W',4,'N'},{121,"EDIT TONE-B",'X',4,'N'},
    {122,"EDIT TONE-C",'Y',4,'N'},{123,"EDIT TONE-D",'Z',4,'N'}
};

int envelopeForInstrument(int id)
{
    // Preserve the envelope metadata of ordinary, decaying and extendable presets.
    switch (id)
    {
        case 4: case 5: case 6: case 17: case 21:
        case 40: case 48: case 55: case 56: case 57:
            return 1;
        case 7: case 30: case 33: case 34: case 36:
        case 43: case 45: case 66: case 67:
            return 3;
        case 24: case 25: case 26: case 27: case 28:
        case 37: case 41: case 51: case 60: case 61: case 62:
            return 5;
        case 29:
            return 7;
        default:
            return 0;
    }
}

int codeIndex(std::string_view codes,char code){const auto pos=codes.find(code);return pos==codes.npos?0:int(pos);}
[[noreturn]] void invalid(){throw std::invalid_argument("Invalid or unsupported RasterTone SFX file");}
using nlohmann::json;
int integer(const json &j){if(!j.is_number_integer() || j.get<double>()< -2147483648. || j.get<double>()>2147483647.)invalid();return j.get<int>();}
int property(const json &j,const char *key,int fallback){return j.contains(key)?integer(j.at(key)):fallback;}
RasterSfxPreset parseOne(const json &j,std::string_view name,int ordinal){
    if(!j.is_object())invalid();RasterSfxPreset result;result.customTones=defaultRasterToneBank();auto &q=result.sequence;
    q.sourceId=property(j,"id",ordinal);q.name=std::to_string(q.sourceId)+"  "+j.value("title",std::string(name));if(q.name.size()>256)invalid();q.secondsPerTick=std::clamp(property(j,"speed",15)/120.,.002,2.);
    auto tables=[&](const char *key,auto select,float low,float high){if(!j.contains(key))return;const auto &list=j.at(key);if(!list.is_array() || list.size()>4)invalid();for(unsigned i=0;i<list.size();++i){auto &out=select(result.customTones[i]);if(!list[i].is_array() || list[i].size()>out.size())invalid();for(unsigned k=0;k<list[i].size();++k){if(!list[i][k].is_number())invalid();const float v=list[i][k].get<float>()/32.f;if(!std::isfinite(v))invalid();out[k]=std::clamp(v,low,high);}}};
    tables("wave_memory_table_list",[](auto &t)->auto&{return t.waveform;},-1,1);tables("sampling_modulator_table_list",[](auto &t)->auto&{return t.pitch;},-1,1);tables("wave_memory_volume_table_list",[](auto &t)->auto&{return t.volume;},0,1);
    auto ints=[&](const char *key,auto setter){if(!j.contains(key))return;const auto &list=j.at(key);if(!list.is_array() || list.size()>4)invalid();for(unsigned i=0;i<list.size();++i)setter(result.customTones[i],list[i].is_boolean()?int(list[i].get<bool>()):integer(list[i]));};
    ints("wave_memory_type_list",[](auto &t,int v){t.waveformType=std::clamp(v,0,1);});ints("wave_memory_waveform_amplitude_list",[](auto &t,int v){t.amplitude=std::clamp(v,1,7);});ints("sampling_modulator_speed_list",[](auto &t,int v){t.pitchSpeed=std::clamp(v,1,99);});ints("sampling_modulator_pitch_depth_list",[](auto &t,int v){t.pitchDepth=std::clamp(v,1,48);});ints("sampling_modulator_no_loop_list",[](auto &t,int v){t.pitchOneShot=v!=0;});ints("wave_memory_volume_speed_list",[](auto &t,int v){t.volumeSpeed=std::clamp(v,1,99);});ints("wave_memory_volume_depth_list",[](auto &t,int v){t.volumeDepth=std::clamp(v,1,48);});ints("wave_memory_volume_no_loop_list",[](auto &t,int v){t.volumeOneShot=v!=0;});ints("wave_memory_volume_curve_type_list",[](auto &t,int v){t.volumeCurveType=std::clamp(v,0,1);});
    if(j.contains("wave_memory_effect_list")){const auto &list=j.at("wave_memory_effect_list");if(!list.is_array() || list.size()>4)invalid();for(unsigned i=0;i<list.size();++i){const auto code=list[i].get<std::string>();result.customTones[i].effect=code.empty()?0:codeIndex("NSVFIDHTAWOP*-+E",code[0]);}}
    auto append=[&](RasterStep e){if(q.events.size()>=4096)invalid();q.events.push_back(e);};
    if(j.contains("events")){if(!j.at("events").is_array())invalid();for(const auto &row:j.at("events")){if(!row.is_array() || row.size()!=9)invalid();append({integer(row[0]),integer(row[1]),integer(row[2]),integer(row[3]),integer(row[4]),integer(row[5]),integer(row[6]),integer(row[7]),integer(row[8])});}}
    else {if(!j.value("__LCMusic__",false))invalid();const auto &lanes=j.at("channels").at("channels");if(!lanes.is_array() || lanes.size()>16)invalid();for(unsigned lane=0;lane<lanes.size();++lane){if(!lanes[lane].contains("sl"))continue;const auto &pages=lanes[lane].at("sl");if(!pages.is_array() || pages.size()>4096)invalid();for(unsigned page=0;page<pages.size();++page){if(!pages[page].contains("vl"))continue;const auto &steps=pages[page].at("vl");if(!steps.is_array() || steps.size()>32)invalid();for(unsigned step=0;step<steps.size();++step){const auto &v=steps[step];if(!v.is_object() || !v.contains("n") || v.at("n").is_null())continue;const int note=integer(v.at("n"));if(note<0 || note>127)continue;append({int(page*32+step),int(lane),note,property(v,"t",0),property(v,"v",4),property(v,"f",0),property(v,"x",12),property(v,"p",0),property(v,"e",0)});}}}}
    if(q.events.empty())invalid();std::stable_sort(q.events.begin(),q.events.end(),[](const auto &a,const auto &b){return a.tick<b.tick;});std::vector<int> notes;for(const auto &e:q.events)notes.push_back(e.note);std::sort(notes.begin(),notes.end());q.rootNote=notes[notes.size()/2];if(q.events.back().tick>131072)invalid();q.lengthTicks=q.events.back().tick+2;
    RasterSettings settings;settings.sequence=q;settings.customTones=result.customTones;validateRasterSettings(settings);return result;
}
}
const std::vector<RasterNamedPreset> &rasterNamedPresets(){static const auto list=[] {std::vector<RasterNamedPreset> result;for(const auto &d:instruments)result.push_back({d.id,d.name,codeIndex("TSPNAIFULDOH=><WXYZ",d.tone),d.volume,codeIndex("NSVFIDHTAWOP*-+E",d.effect),envelopeForInstrument(d.id)});return result;}();return list;}
void applyRasterNamedPreset(RasterSettings &settings,int &tone,int id){for(const auto &preset:rasterNamedPresets())if(preset.id==id){settings.namedPreset=id;settings.sequence.reset();settings.volume=preset.volume;settings.effect=preset.effect;settings.envelope=preset.envelope;tone=preset.tone;if(tone>=15 && !settings.customTones)settings.customTones=defaultRasterToneBank();return;}invalid();}
RasterSettings initialRasterSettings(int &tone) {
    RasterSettings settings;
    applyRasterNamedPreset(settings,tone,rasterFirstCustomPreset);
    settings.volume=RasterSettings::defaultVolume;
    settings.internalRate=48000;
    settings.extension=1; // Extension line. Empty legacy states retain their original gate.
    return settings;
}
std::vector<RasterSfxPreset> parseRasterSfx(std::string_view text,std::string_view name){
    if(text.empty() || text.size()>8*1024*1024)invalid();try{auto j=json::parse(text,nullptr,false);if(j.is_discarded()){std::istringstream stream{std::string(text)};std::string line;bool found=false;while(std::getline(stream,line))if(line.find("\"__LCMusic__\"")!=line.npos){auto item=json::parse(line);if(item.value("__LCMusic__",false)){if(found)invalid();j=std::move(item);found=true;}}if(!found)invalid();}
        std::vector<RasterSfxPreset> result;if(j.contains("presets")){const auto &items=j.at("presets");if(!j.is_object() || !j.contains("version") || integer(j.at("version"))!=1 || !items.is_array() || items.empty() || items.size()>512)invalid();for(unsigned i=0;i<items.size();++i)result.push_back(parseOne(items[i],name,int(i)));}else result.push_back(parseOne(j,name,0));std::set<std::string> names;for(const auto &p:result)if(!names.insert(p.sequence.name).second)invalid();return result;
    }catch(const json::exception &){invalid();}
}
std::vector<RasterSfxPreset> importRasterSfx(const std::filesystem::path &path){const auto size=std::filesystem::file_size(path);if(!size || size>8*1024*1024)invalid();std::ifstream stream(path,std::ios::binary);std::string text(std::size_t(size),'\0');stream.read(text.data(),text.size());if(stream.gcount()!=std::streamsize(size) || stream.peek()!=std::char_traits<char>::eof())invalid();return parseRasterSfx(text,pathToUtf8(path.stem()));}
}
