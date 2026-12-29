// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/MidiTuningPlan.h"
#include "engine/MidiPlayback.h"
#include "core/ChannelSolo.h"
#include "core/ScalaExport.h"
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <fstream>
#include <map>
#include <tuple>

namespace cw {
namespace {
namespace fs=std::filesystem;
void checkCancel(const std::atomic<bool> *cancel){
    if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");
}

// Keep both the source MIDI and the archive off the heap. Stream callbacks
// also allow Unicode paths on Windows without converting them to ANSI.
class Archive {
    fs::path temporary;
    std::ofstream stream;
    mz_zip_archive zip{};
    const std::atomic<bool> *cancel;
    static size_t write(void *context,mz_uint64 pos,const void *buffer,size_t size){
        auto &self=*static_cast<Archive *>(context);
        if(self.cancel && self.cancel->load(std::memory_order_relaxed))return 0;
        self.stream.seekp(std::streamoff(pos));
        self.stream.write(static_cast<const char *>(buffer),std::streamsize(size));
        return self.stream?size:0;
    }
    static size_t read(void *context,mz_uint64 pos,void *buffer,size_t size){
        auto &file=*static_cast<std::ifstream *>(context);
        file.seekg(std::streamoff(pos));
        file.read(static_cast<char *>(buffer),std::streamsize(size));
        return size_t(file.gcount());
    }
    void require(bool ok) const {
        checkCancel(cancel);
        if(!ok)throw std::runtime_error("Cannot write MIDI tuning archive.");
    }
public:
    Archive(const fs::path &output,const std::atomic<bool> *stop):
        temporary(output.parent_path()/(newId()+".tmp")),cancel(stop){}
    void start(const fs::path &midi){
        checkCancel(cancel);
        stream.open(temporary,std::ios::binary);
        zip.m_pWrite=write;zip.m_pIO_opaque=this;
        require(stream && mz_zip_writer_init(&zip,0));
        std::ifstream file(midi,std::ios::binary);
        const auto size=fs::file_size(midi);
        require(file && size && mz_zip_writer_add_read_buf_callback(&zip,"score.mid",read,&file,size,
                    nullptr,nullptr,0,MZ_BEST_SPEED,nullptr,0,nullptr,0) && !file.bad());
        file.clear();
        require(file.tellg()==std::streamoff(size));
    }
    void add(const std::string &name,const std::string &text){
        require(mz_zip_writer_add_mem(&zip,name.c_str(),text.data(),text.size(),MZ_BEST_SPEED));
    }
    void finish(const fs::path &output){
        require(mz_zip_writer_finalize_archive(&zip));
        require(mz_zip_writer_end(&zip));
        stream.close();require(bool(stream));
        if(fs::exists(output))throw std::runtime_error("Output exists; choose a new filename");
        fs::rename(temporary,output);
    }
    ~Archive(){
        if(zip.m_pState)mz_zip_writer_end(&zip);
        stream.close();
        std::error_code ec;fs::remove(temporary,ec);
    }
};
std::string cleanField(std::string value){
    for(auto &c:value)if(c=='\t'||c=='\n'||c=='\r')c=' ';
    return value.empty()?"-":value;
}
// Escape non-ASCII metadata only in the text index. Keep original names in tuning files.
std::string field(std::string value){
    value=cleanField(std::move(value));
    if(std::ranges::all_of(value,[](unsigned char c){return c<128;}))return value;
    const auto encoded=nlohmann::json(value).dump(-1,' ',true,nlohmann::json::error_handler_t::replace);
    return encoded.substr(1,encoded.size()-2);
}
std::string jsonString(const std::string &value){
    return nlohmann::json(cleanField(value)).dump(-1,' ',false,nlohmann::json::error_handler_t::replace);
}
double degreeCents(const std::vector<double> &degrees,std::int64_t step){
    const auto size=std::int64_t(degrees.size()-1);
    const auto index=(step%size+size)%size;
    return degrees[std::size_t(index)]+double((step-index)/size)*degrees.back();
}
KeyboardMapping linearMapping(const std::vector<double> &degrees,int unison,double root){
    KeyboardMapping map;
    map.formalOctave=int(degrees.size())-1;
    map.middleKey=std::clamp(unison,0,127);
    if(map.middleKey!=unison){
        map.size=map.formalOctave=1;
        map.degrees={map.middleKey-unison};
    }
    map.referenceKey=map.middleKey;map.referenceHz=root;
    if(map.middleKey!=unison || root<1. || root>1.e6){
        map.referenceHz=0.;
        for(int k=0;k<128;++k){
            const auto hz=root*std::exp2(degreeCents(degrees,k-unison)/1200.);
            if(hz>=1. && hz<=1.e6){map.referenceKey=k;map.referenceHz=hz;break;}
        }
    }
    validateKeyboardMapping(map);
    return map;
}
std::string sonicWeave(const std::string &title,const std::vector<double> &degrees,double root){
    std::ostringstream out;out.imbue(std::locale::classic());
    out<<jsonString(title)<<"\n"<<std::fixed<<std::setprecision(17)
       <<"1 = [1 "<<1200.*std::log2(root)<<">@Hz.rc\n";
    for(std::size_t i=1;i<degrees.size();++i)out<<'['<<degrees[i]<<">@rc\n";
    return out.str();
}
// AnaMark Exact Tuning already encodes the final key pitches, not the source
// scale degrees. Its companion KBM gates unused keys without remapping twice.
std::string anaMark(const TuningScale &scale,KeyboardMapping &companion){
    const auto &mapping=*scale.keyboardMapping;
    std::array<double,128> offsets{};
    constexpr double base=8.175798915643707;
    for(int i=0;i<128;++i)offsets[i]=100.*i;
    const auto keys=mappedKeyFrequencies(scale);
    for(auto [key,hz]:keys)offsets[key]=1200.*std::log2(hz/base);
    companion.middleKey=0;
    companion.size=companion.formalOctave=128;
    companion.degrees.assign(128,std::nullopt);
    for(auto [key,hz]:keys)companion.degrees[key]=key;
    companion.degrees[mapping.referenceKey]=mapping.referenceKey;
    offsets[mapping.referenceKey]=1200.*std::log2(mapping.referenceHz/base);
    std::ostringstream out;out.imbue(std::locale::classic());
    out<<"[Tuning]\r\n";
    for(int i=0;i<128;++i)out<<"note "<<i<<" = "<<std::llround(offsets[i])<<"\r\n";
    out<<"\r\n[Scale Begin]\r\nFormat = \"AnaMark-TUN\"\r\nFormatVersion = 100\r\n"
          "FormatSpecs = \"http://www.mark-henning.de/eternity/tuningspecs.html\"\r\n"
          "\r\n[Info]\r\nName = "<<jsonString(scale.name)<<"\r\n\r\n[Exact Tuning]\r\n"
       <<std::fixed<<std::setprecision(17)<<"BaseFreq = "<<base<<"\r\n";
    for(int i=0;i<128;++i)out<<"note "<<i<<" = "<<offsets[i]<<"\r\n";
    out<<"\r\n[Scale End]\r\n";
    return out.str();
}

using Source=MidiTuningPlan::Source;
using Span=MidiTuningPlan::Span;
struct MappedScale {
    std::string scl;
    TuningScale scale;
    std::vector<double> degrees;
    double root;
};
// Both the MIDI writer and the file catalog must use exactly the same KBM,
// including a non-C4 unison and the project's static concert pitch.
MappedScale materialize(Source source,double reference){
    const auto &original=*source.scale;
    if(!original.periodic())throw std::runtime_error("Scala export requires a repeating scale.");
    auto scl=serializeScala(original,source.edo);
    auto scale=original.mode=="edo"?parseScala(scl):original;
    auto degrees=scaleCents(scale);
    double root=reference*std::exp2(original.rootCents/1200.);
    if(original.keyboardMapping){
        const auto &map=*original.keyboardMapping;
        root=map.referenceHz*std::exp2(-degreeCents(degrees,*keyboardDegree(map,map.referenceKey))/1200.);
        scale.keyboardMapping=map;
    }else scale.keyboardMapping=linearMapping(degrees,source.unison(),root);
    return {std::move(scl),std::move(scale),std::move(degrees),root};
}
struct Files {std::string scale,kbm;};
class Catalog {
    Archive &zip;
    MidiTuningBundle options;
    double reference;
    std::map<std::tuple<const TuningScale *,int,int>,Files> bySource;
    std::map<std::pair<std::string,std::string>,Files> byContent;
public:
    std::ostringstream info;
    Catalog(Archive &z,MidiTuningBundle o,double hz):zip(z),options(o),reference(hz){
        info.imbue(std::locale::classic());
        info<<"[Files]\nScale\tKBM\t1/1 Hz\tMiddle key\tReference key\tReference Hz\tName\n";
    }
    Files get(Source source){
        const auto key=std::tuple{source.scale,source.edo,source.unison()};
        if(auto cached=bySource.find(key);cached!=bySource.end())return cached->second;
        auto [scl,scale,degrees,root]=materialize(source,reference);
        const auto &mapping=*scale.keyboardMapping;
        auto [it,added]=byContent.try_emplace(std::pair{scl,serializeKeyboardMapping(mapping)});
        if(added){
            const auto index=std::to_string(byContent.size());
            auto companion=mapping;
            auto &files=it->second;
            std::string text;
            switch(options.format){
            case MidiTuningFormat::Scala:files.scale=index+".scl";text=std::move(scl);break;
            case MidiTuningFormat::AnaMark:files.scale=index+".tun";text=anaMark(scale,companion);break;
            case MidiTuningFormat::SonicWeave:files.scale=index+".swi";text=sonicWeave(scale.name,degrees,root);break;
            default:throw std::invalid_argument("Unknown tuning file format");
            }
            zip.add(files.scale,text);
            files.kbm=options.includeMapping?index+".kbm":"-";
            if(options.includeMapping)zip.add(files.kbm,serializeKeyboardMapping(companion));
            info<<files.scale<<'\t'<<files.kbm<<'\t'<<std::setprecision(17)<<root<<'\t'<<mapping.middleKey
                <<'\t'<<mapping.referenceKey<<'\t'<<mapping.referenceHz<<'\t'<<field(scale.name)<<'\n';
        }
        return bySource.emplace(key,it->second).first->second;
    }
};

using Marks=std::vector<const Marker *>;
Source markerSource(const Marker &m){return {&m.scaleGrid->scale,m.scaleGrid->edo,&m};}
const Marker *atOrBefore(const Marks &marks,double beat){
    const auto it=std::upper_bound(marks.begin(),marks.end(),beat,
        [](double t,const Marker *m){return t<m->at.value();});
    return it==marks.begin()?nullptr:*std::prev(it);
}
using MarkerIndex=std::map<std::pair<std::string,std::string>,Marks>;
MarkerIndex markerIndex(const Document &doc){
    MarkerIndex markers;
    for(const auto &m:doc.markers)if(m.type=="scale" && m.scaleGrid)
        markers[{m.patternId,m.channelId}].push_back(&m);
    for(auto &[_,list]:markers)
        std::ranges::stable_sort(list,{},[](const Marker *m){return m->at.value();});
    return markers;
}
std::vector<Span> tuningSpans(const Document &doc,const std::atomic<bool> *cancel){
    auto markers=markerIndex(doc);
    const auto &global=markers[{}];
    const Source base{&doc.tuning,doc.edo};
    std::map<std::string,const Pattern *> patterns;
    std::map<std::string,const Channel *> channels;
    for(const auto &pattern:doc.patterns)patterns[pattern.id]=&pattern;
    for(const auto &ch:doc.channels)channels[ch.id]=&ch;

    std::vector<Span> spans;
    const bool solo=hasChannelSolo(doc);
    // Use the exact clip projection used by MIDI, including slices, row
    // mutes, pre-roll and partial opening/closing cycles.
    for(const auto &clip:doc.clips){
        if(clip.muted)continue;
        const auto &pattern=*patterns.at(clip.patternId);
        std::set<std::string_view> ids;
        for(const auto &n:pattern.notes)if(!n.muted && clip.includesChannel(n.channelId))ids.insert(n.channelId);
        for(const auto &c:pattern.midiControls)if(clip.includesChannel(c.channelId))ids.insert(c.channelId);
        const auto *grid=patternTuningGrid(doc,pattern);
        const auto fallback=grid?Source{&grid->scale,grid->edo}:base;
        const auto repetitions=clipCycleCount(clip);
        const double period=clip.repeat?clip.loopLength.value():clip.length.value();
        for(auto id:ids){
            const std::string source(id);
            const auto &instrument=*channels.at(clip.channelId.empty()?source:clip.channelId);
            if(channelMutedByMix(instrument.muted,instrument.solo,solo))continue;
            const auto &local=markers[{pattern.id,source}];
            const auto &channel=markers[{"",instrument.id}];
            for(unsigned cycle=0;cycle<repetitions;++cycle){
                checkCancel(cancel);
                const double from=clip.start.value()+period*cycle;
                const double until=clip.start.value()+std::min(clip.length.value(),period*(cycle+1));
                const double offset=clip.sourceOffset.value();
                // A marker before the trimmed start remains in force at the
                // opening. The next cycle starts again at the source offset.
                std::map<double,Source> changes;
                const auto *a=atOrBefore(global,from),*b=atOrBefore(channel,from);
                if(b && (!a || b->at.value()>=a->at.value()))a=b;
                changes[from]=a?markerSource(*a):fallback;
                const auto project=[&](const Marks &list,double start){
                    auto it=std::upper_bound(list.begin(),list.end(),start,[](double t,const Marker *m){return t<m->at.value();});
                    for(;it!=list.end();++it){
                        const double at=from+((*it)->at.value()-start);
                        if(at>=until)break;
                        changes[at]=markerSource(**it);
                    }
                };
                project(global,from);project(channel,from);
                if(const auto *m=atOrBefore(local,offset))changes[from]=markerSource(*m);
                project(local,offset);
                bool overridden=false;
                for(auto it=changes.begin();it!=changes.end();++it){
                    const auto *marker=it->second.marker;
                    if(marker && !marker->patternId.empty())overridden=true;
                    else if(overridden)continue;
                    if(it!=changes.begin())spans.back().end=it->first;
                    if(spans.size()>=1000000)throw std::runtime_error("MIDI tuning timeline too large.");
                    spans.push_back({it->first,until,offset+(it->first-from),&clip,&pattern,&instrument,id,cycle,it->second});
                }
            }
        }
    }
    std::ranges::stable_sort(spans,{},&Span::start);
    return spans;
}
std::int64_t tick(double beat){return std::llround(beat*960.);}
void timeline(const Document &doc,Archive &zip,const MidiTuningPlan &plan,MidiTuningBundle options,double lead,
              const std::atomic<bool> *cancel){
    Catalog files(zip,options,doc.referenceHz);
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text<<"Centweave MIDI 1.0   score.mid   PPQ=960   A4="<<std::setprecision(15)<<doc.referenceHz
        <<" Hz   Pre-roll="<<lead<<" beats\n"
        <<"Read overlapping intervals separately for each clip and instrument.\n"
        <<"Beats are zero-based quarter notes. Intervals are [start,end). Local instrument markers override arrangement markers.\n"
        <<"Load each scale and its mapping for the matching MIDI keys. No MTS tuning is embedded.\n"
        <<"Pitch bends carry performance curves, slides and residual offsets only. Keep the onset tuning until release.\n"
        <<"For overlapping tunings use separate receivers. Note mappings use zero-based ports and channels 1-16.\n"
        <<"Identical scales, reference frequencies and mappings share a file number. Source markers use local beats for patterns, song beats otherwise.\n";
    if(options.format==MidiTuningFormat::AnaMark)
        text<<"TUN stores final frequencies. KBM masks unmapped keys (12-EDO placeholders in TUN).\n";
    if(!options.includeMapping)text<<"No KBM requested. Custom key assignments may require manual mapping.\n";
    if(const auto *curve=referenceAutomation(doc)){
        text<<"\n[A4 automation]\nFiles use the static project A4. MIDI retains the performance.\n"
            <<"Beat\tTick\tHz\tShape\tStep="<<curve->step<<"\n";
        for(const auto &p:curve->points)text<<p.at.value()<<'\t'<<tick(p.at.value())<<'\t'<<p.value<<'\t'<<int(p.shape)<<'\n';
    }
    auto markers=markerIndex(doc);
    const auto &global=markers[{}];
    const Source base{&doc.tuning,doc.edo};
    text<<"\n[Markers]\nScope\tBeat\tTick\tScale\tKBM\tPattern ID\tInstrument ID\tLabel\tMarker ID\n";
    for(const auto &[scope,list]:markers)for(const auto *m:list){
        checkCancel(cancel);
        const auto pair=files.get(markerSource(*m));
        text<<(!scope.first.empty()?"Pattern":!scope.second.empty()?"Instrument":"Arrangement")
            <<'\t'<<m->at.value()<<'\t'<<tick(m->at.value())<<'\t'<<pair.scale<<'\t'<<pair.kbm
            <<'\t'<<field(scope.first)<<'\t'<<field(scope.second)<<'\t'<<field(m->label)<<'\t'<<field(m->id)<<'\n';
    }
    const auto &spans=plan.spans;
    const TempoMap tempo(doc);
    text<<"\n[Timeline]\nStart beat\tEnd beat\tStart tick\tEnd tick\tStart s\tEnd s\tScale\tKBM\t"
          "Pattern\tInstrument\tRow\tCycle\tSource beat\tPattern ID\tSource instrument ID\tOutput instrument ID\tClip ID\tMarker ID\n";
    for(const auto &span:spans){
        checkCancel(cancel);
        const auto pair=files.get(span.tuning);
        text<<span.start<<'\t'<<span.end<<'\t'<<tick(span.start)<<'\t'<<tick(span.end)<<'\t'
            <<tempo.secondsAt(span.start)<<'\t'<<tempo.secondsAt(span.end)<<'\t'<<pair.scale<<'\t'<<pair.kbm<<'\t'
            <<field(span.pattern->name)<<'\t'<<field(span.instrument->name)<<'\t'<<span.clip->row+1<<'\t'<<span.cycle+1<<'\t'
            <<span.local<<'\t'<<field(span.pattern->id)<<'\t'<<field(std::string(span.sourceId))<<'\t'<<field(span.instrument->id)
            <<'\t'<<field(span.clip->id)<<'\t'<<(span.tuning.marker?field(span.tuning.marker->id):"-")<<'\n';
    }
    if(spans.empty() && global.empty())files.get(base);
    // A track may change channels or ports under polyphony. Record the actual
    // Note On route, so a sustained note still has an unambiguous tuning.
    text<<"\n[Note mappings]\nTick\tPort\tChannel\tKey\tScale\tKBM\tTimeline row (1-based)\n";
    for(const auto &on:plan.onsets){
        checkCancel(cancel);
        const auto pair=files.get(spans.at(on.key.span).tuning);
        text<<on.tick<<'\t'<<on.port<<'\t'<<on.channel+1<<'\t'<<on.key.number<<'\t'
            <<pair.scale<<'\t'<<pair.kbm<<'\t'<<on.key.span+1<<'\n';
    }
    text<<'\n'<<files.info.str();
    zip.add("timing.txt",std::move(text).str());
}
} // namespace

MidiTuningPlan planMidiTunings(const Document &doc,const std::atomic<bool> *cancel){
    MidiTuningPlan plan;
    plan.spans=tuningSpans(doc,cancel);
    using Lane=std::tuple<std::string_view,std::string_view,unsigned>;
    std::map<Lane,std::vector<std::size_t>> lanes;
    std::map<const Clip *,const Pattern *> clips;
    for(std::size_t i=0;i<plan.spans.size();++i){
        const auto &span=plan.spans[i];
        lanes[{span.clip->id,span.sourceId,span.cycle}].push_back(i);
        clips.emplace(span.clip,span.pattern);
    }
    // Ascending physical keys, including sparse and non-monotone mappings.
    // Resolve only the written pitch. Bends, portamento and dynamic A4 belong
    // to the rendered trajectory, never to the choice of a new MIDI key.
    using Table=std::vector<std::pair<int,double>>;
    std::map<std::tuple<const TuningScale *,int,int>,Table> tables;
    for(const auto &[clip,pattern]:clips){
        checkCancel(cancel);
        for(const auto &note:midiClipNotes(*clip,*pattern,{.cancelled=cancel})){
            checkCancel(cancel);
            const auto lane=lanes.find({clip->id,note.note->channelId,note.repeatIndex});
            if(lane==lanes.end())continue; // muted by the mix
            const auto &indices=lane->second;
            const double at=clip->start.value()+note.start;
            const auto after=std::upper_bound(indices.begin(),indices.end(),at+1.e-10,
                [&](double beat,std::size_t i){return beat<plan.spans[i].start;});
            if(after==indices.begin())throw std::runtime_error("Missing MIDI tuning at note onset");
            const auto index=*std::prev(after);
            const auto &source=plan.spans[index].tuning;
            auto [it,fresh]=tables.try_emplace(std::tuple{source.scale,source.edo,source.unison()});
            auto &keys=it->second;
            if(fresh){
                keys=mappedKeyFrequencies(materialize(source,doc.referenceHz).scale);
                if(keys.empty())throw std::runtime_error("Keyboard mapping has no playable keys");
                for(auto &entry:keys)entry.second=69.+12.*std::log2(entry.second/440.);
            }
            const double written=69.+12.*std::log2(note.note->pitch.hz(doc.referenceHz)/440.);
            const auto &nearest=*std::ranges::min_element(keys,{},[&](const auto &k){return std::abs(k.second-written);});
            if(!plan.keys.emplace(midiRuntimeId(*clip,note),MidiTuningPlan::Key{nearest.first,nearest.second,index}).second)
                throw std::runtime_error("Runtime note identity collision");
        }
    }
    return plan;
}

void writeMidiTuningZip(const Document &doc,const std::filesystem::path &midi,const std::filesystem::path &output,
                        const MidiTuningPlan &plan,MidiTuningBundle options,double lead,const std::atomic<bool> *cancel){
    Archive zip(output,cancel);
    zip.start(midi);
    timeline(doc,zip,plan,options,lead,cancel);
    zip.finish(output);
}
} // namespace cw
