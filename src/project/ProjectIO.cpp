// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/PluginAutomationTarget.h"
#include "core/PluginFormat.h"
#include "plugins/HostPitch.h"
#include "core/EffectAutomationTarget.h"
#include "core/BuiltinEffectAutomation.h"
#include "core/EqAutomationTarget.h"
#include "core/PedalAutomation.h"
#include "project/ProjectIO.h"
#include "project/BundledAssets.h"
#include "core/ScaleAppearance.h"
#include "core/DisabledDegrees.h"
#include "core/RankScale.h"
#include "core/TuningRatio.h"
#include "core/PitchLinks.h"
#include "core/Fjs.h"
#include "core/IntervalMapping.h"
#include "project/IntervalMappingIO.h"
#include "core/AdaptiveJI.h"
#include "project/InstrumentKeyLabelIO.h"
#include "core/KeyboardRows.h"
#include "core/PatternEdit.h"
#include <unordered_map>
#include "project/MidiSysExCodec.h"
#include "core/Paths.h"
#include "core/RasterSettings.h"
#include <bit>
#include <fstream>
#include <memory>
#include <numeric>
#include <miniz.h>
#include "project/KeyboardMappingFile.h"
#include <nlohmann/json.hpp>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
namespace cw {
using nlohmann::json;
namespace {
json scaleAppearanceData(const ScaleAppearance &a) {
    auto rows=json::array();
    for (const auto &[id, style] : a.degrees)
        rows.push_back({{"id",id},{"degreeName",style.degreeName},{"noteName",style.noteName},
                        {"background",style.background},{"noteColor",style.noteColor}});
    json data = {{"frameworkBackground",a.frameworkBackground},{"frameworkDegrees",a.frameworkDegrees},
                 {"frameworkNotes",a.frameworkNotes},{"degrees",std::move(rows)},
                 {"backgroundEnabled",a.backgroundEnabled},{"degreesEnabled",a.degreesEnabled},
                 {"noteColorsEnabled",a.noteColorsEnabled}};
    if (!a.octaveLabels.empty()) data["octaveLabels"] = a.octaveLabels;
    if(!a.wartBasis.empty())data["wartBasis"]=a.wartBasis;
    if(!a.basisWarts.empty())data["basisWarts"]=a.basisWarts;
    if (!a.wart.empty() || a.frameworkDegrees || a.frameworkNotes || a.frameworkBackground) data["wart"] = a.wart;
    return data;
}

ScaleAppearance readScaleAppearance(const json &data, const PatternPitchGrid *grid) {
    ScaleAppearance result;
    result.wartBasis=data.value("wartBasis",std::string{});
    result.basisWarts=data.value("basisWarts",std::vector<int>{});
    result.wart=data.value("wart",std::string{});
    result.frameworkBackground=data.value("frameworkBackground",false);
    result.frameworkDegrees=data.value("frameworkDegrees",false);
    result.frameworkNotes=data.value("frameworkNotes",false);
    if (!data.contains("wart") && grid && (result.frameworkDegrees || result.frameworkNotes || result.frameworkBackground)) {
        // Older projects always spelled 13 and 18 EDO using the narrower fifth.
        const auto naming=frameworkAppearanceGrid(*grid);
        if (naming && naming->scale.mode=="edo" && (naming->edo==13 || naming->edo==18))
            result.wart=std::to_string(naming->edo)+"b";
    }
    result.backgroundEnabled=data.value("backgroundEnabled",true);
    result.degreesEnabled=data.value("degreesEnabled",true);
    result.noteColorsEnabled=data.value("noteColorsEnabled",true);
    if (const auto labels = data.find("octaveLabels"); labels != data.end()) {
        if (!labels->is_array() || labels->size() > ScaleAppearance::lastOctave - ScaleAppearance::firstOctave + 1)
            throw std::invalid_argument("Invalid scale appearance preset.");
        for (const auto &row : *labels)
            if (!row.is_array() || row.size() != 2 || !row[0].is_number_integer() ||
                row[0] < ScaleAppearance::firstOctave || row[0] > ScaleAppearance::lastOctave || !row[1].is_string() ||
                !result.octaveLabels.emplace(row[0].get<int>(), row[1].get<std::string>()).second)
                throw std::invalid_argument("Invalid scale appearance preset.");
    }
    const auto &rows=data.at("degrees");
    if (!rows.is_array() || rows.size()>maxTuningDegrees) throw std::invalid_argument("Invalid scale appearance preset.");
    for (const auto &row : rows) {
        const auto id=row.at("id").get<int>();
        if (!result.degrees.emplace(id,ScaleDegreeAppearance{row.value("degreeName",""),row.value("noteName",""),
                                             row.value("background",""),row.value("noteColor","")}).second)
            throw std::invalid_argument("Invalid scale appearance preset.");
    }
    return result;
}
}

void saveScaleAppearancePreset(const std::filesystem::path &path,const PatternPitchGrid &grid,const ScaleAppearance &appearance,
                               const std::vector<int> &disabledDegrees) {
    validateScaleAppearance(appearance,grid);
    const AppearancePitchGrid layout(grid,440.);
    json data={{"mapped",layout.mapped()},{"keys",layout.keys()},
               {"bounded",!grid.scale.periodic()},{"partialIds",grid.scale.partialIds},
               {"positions",layout.positions()},{"appearance",scaleAppearanceData(appearance)}};
    if(!disabledDegrees.empty()) {
        data["disabledDegrees"]=disabledDegrees;
        readDisabledDegrees(data,&grid);
    }
    savePresetData({{"format","Centweave preset"},{"version",1},{"target","scale-appearance"},{"project",data}},path);
}

ScaleAppearance loadScaleAppearancePreset(const std::filesystem::path &path,const PatternPitchGrid &grid,
                                         std::vector<int> *disabledDegrees) {
    std::error_code error;
    const auto status=std::filesystem::status(path,error);
    if (error==std::errc::no_such_file_or_directory || status.type()==std::filesystem::file_type::not_found)
        throw std::invalid_argument("The selected scale appearance preset file does not exist.");
    if (error || !std::filesystem::is_regular_file(status))
        throw std::runtime_error("Cannot read the scale appearance preset.");
    json preset;
    try {preset=loadPresetData(path);}
    catch (const std::filesystem::filesystem_error &) {
        throw std::runtime_error("Cannot read the scale appearance preset.");
    }
    if (preset.at("target")!="scale-appearance") throw std::invalid_argument("Invalid scale appearance preset.");
    const auto &data=preset.at("project");
    const AppearancePitchGrid layout(grid,440.);
    if (data.value("bounded",false)!=!grid.scale.periodic() || data.value("partialIds",false)!=grid.scale.partialIds ||
        data.at("mapped")!=layout.mapped() || data.at("keys")!=json(layout.keys()))
        throw std::invalid_argument("This preset uses a different pitch grid.");
    const auto positions=data.at("positions").get<std::vector<double>>();
    if (!std::ranges::equal(positions,layout.positions(),[](double a,double b){return std::abs(a-b)<.001;}))
        throw std::invalid_argument("This preset uses a different pitch grid.");
    auto appearance=readScaleAppearance(data.at("appearance"),&grid);
    validateScaleAppearance(appearance,grid);
    if(disabledDegrees)*disabledDegrees=readDisabledDegrees(data,&grid);
    return appearance;
}
namespace {
constexpr auto keyLabelFileKind = "centweave.instrument-key-labels";
constexpr int hiddenKeyLabelFileVersion = 2;
constexpr int keyLabelFileVersion = 3;
constexpr std::streamoff keyLabelFileLimit = 8 * 1024 * 1024;

bool hidesPitchName(const std::map<int, InstrumentKeyLabel> &labels) {
    return std::ranges::any_of(labels, [](const auto &entry) { return entry.second.hidePitchName; });
}
template<class Key>
json keyLabelsJson(const std::map<Key, InstrumentKeyLabel> &labels) {
    auto result = json::array();
    for (const auto &[key, label] : labels) {
        auto entry = json::array({key, label.name});
        if (label.hidePitchName) entry.push_back(true);
        result.push_back(std::move(entry));
    }
    return result;
}

template<class Key>
std::map<Key, InstrumentKeyLabel> parseKeyLabels(const json &saved,bool allowHidden,Key minKey,Key maxKey) {
    if (!saved.is_array() || saved.size() > std::uint64_t(maxKey-minKey)+1)
        throw std::runtime_error("Invalid instrument key labels.");
    std::map<Key, InstrumentKeyLabel> labels;
    for (const auto &entry : saved) {
        if (!entry.is_array() || (entry.size() != 2 && !(allowHidden && entry.size() == 3 && entry[2].is_boolean())) ||
            !entry[0].is_number_integer() ||
            entry[0] < minKey || entry[0] > maxKey || !entry[1].is_string())
            throw std::runtime_error("Invalid instrument key label.");
        const auto &label = entry[1].get_ref<const std::string &>();
        const bool hidden = entry.size() == 3 && entry[2].get<bool>();
        const InstrumentKeyLabel value{label,hidden};
        if (!validInstrumentKeyLabel(value) || !labels.emplace(entry[0].get<Key>(),value).second)
            throw std::runtime_error("Invalid instrument key label.");
    }
    return labels;
}

void replaceSavedFile(const std::filesystem::path &temporary, const std::filesystem::path &path, const char *error) {
#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error(error);
#else
    std::error_code result;
    std::filesystem::rename(temporary, path, result);
    if (result) throw std::runtime_error(error);
#endif
}
}

InstrumentKeyLabels loadInstrumentKeyLabels(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > keyLabelFileLimit) throw std::runtime_error("Cannot read the key label file.");
    std::string text(std::size_t(size), '\0');
    input.seekg(0);
    if (!input.read(text.data(), std::streamsize(size))) throw std::runtime_error("Cannot read the key label file.");
    try {
        const auto saved = json::parse(text);
        const auto &version = saved.at("formatVersion");
        if (saved.at("kind") != keyLabelFileKind || !version.is_number_integer() || version < 1 || version > keyLabelFileVersion)
            throw std::runtime_error("Unsupported key label file.");
        InstrumentKeyLabels result;
        result.midi=parseKeyLabels(saved.at("labels"),version>=hiddenKeyLabelFileVersion,Channel::firstRollKey,Channel::lastRollKey);
        if(version==keyLabelFileVersion)
            result.tuned=parseKeyLabels(saved.at("tunedLabels"),true,-maxTunedKeyLabelPitch,maxTunedKeyLabelPitch);
        return result;
    } catch (const json::exception &) {
        throw std::runtime_error("Invalid key label file.");
    }
}

void saveInstrumentKeyLabels(const InstrumentKeyLabels &labels, const std::filesystem::path &path) {
    const auto entries=keyLabelsJson(labels.midi);
    parseKeyLabels(entries,true,Channel::firstRollKey,Channel::lastRollKey);
    const auto tuned=keyLabelsJson(labels.tuned);
    parseKeyLabels(tuned,true,-maxTunedKeyLabelPitch,maxTunedKeyLabelPitch);
    const int version=!labels.tuned.empty()?keyLabelFileVersion:hidesPitchName(labels.midi)?hiddenKeyLabelFileVersion:1;
    json saved{{"kind",keyLabelFileKind},{"formatVersion",version},{"labels",entries}};
    if(!labels.tuned.empty())saved["tunedLabels"]=tuned;
    const auto text=saved.dump(2)+"\n";
    auto temporary = path;
    temporary += "." + newId() + ".tmp";
    constexpr auto error = "Cannot save the key label file.";
    try {
        std::ofstream output(temporary, std::ios::binary);
        output.write(text.data(), std::streamsize(text.size()));
        output.close();
        if (!output) throw std::runtime_error(error);
        replaceSavedFile(temporary, path, error);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}
// Shared read/write policy. Large note projects exceed the old 16 MiB JSON
// ceiling; enforce a finite archive and decompressed limit before allocation.
static constexpr std::uint64_t projectSizeLimit=256ull*1024*1024;
nlohmann::json loadPresetData(const std::filesystem::path &path) {
    const auto size = std::filesystem::file_size(path);
    if (size == 0 || size > projectSizeLimit) throw std::runtime_error("Invalid Centweave preset file.");
    std::ifstream input(path, std::ios::binary);
    std::string text(static_cast<std::size_t>(size), '\0');
    if (!input.read(text.data(), std::streamsize(size))) throw std::runtime_error("Invalid Centweave preset file.");
    auto saved = json::parse(text, nullptr, false);
    if (!saved.is_object() || saved["format"] != "Centweave preset" || saved["version"] != 1 ||
        !saved.contains("project") || !saved["project"].is_object() ||
        !saved.contains("target") || !saved["target"].is_string())
        throw std::runtime_error("Invalid Centweave preset file.");
    return saved;
}
void savePresetData(const nlohmann::json &data, const std::filesystem::path &path) {
    const auto text = data.dump();
    constexpr auto error = "Cannot save the preset file.";
    if (text.size() > projectSizeLimit) throw std::runtime_error(error);
    auto temporary = path;
    temporary += "." + newId() + ".tmp";
    try {
        std::ofstream output(temporary, std::ios::binary);
        output.write(text.data(), std::streamsize(text.size()));
        output.close();
        if (!output) throw std::runtime_error(error);
        replaceSavedFile(temporary, path, error);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}
static json beatJson(Beat b) {
    return json{{"n", std::to_string(b.numerator)}, {"d", std::to_string(b.denominator)}};
}
static Beat readBeat(const json &j) {
    return Beat(std::stoll(j.at("n").get<std::string>()), std::stoll(j.at("d").get<std::string>()));
}
// AJI snapshots are interned per pattern. A long selection normally shares
// one recipe, including the exact recent intervals used at analysis time.
static json pitchJson(const Pitch &value) {
    json pitch = {
        {"binding", value.binding == PitchBinding::AbsoluteHz ? "absolute" : "relative"},
        {"value", value.value}};
    if (value.exactRatio)
        pitch["ratio"] = {{"n", value.exactRatio->numerator},
                          {"d", value.exactRatio->denominator}};
    return pitch;
}
static Pitch readPitch(const json &z) {
    auto binding = z.at("binding").get<std::string>();
    if (binding != "absolute" && binding != "relative")
        throw std::runtime_error("Unknown pitch binding");
    Pitch pitch{binding == "absolute" ? PitchBinding::AbsoluteHz
                                      : PitchBinding::RelativeToReference,
                z.at("value"),
                {}};
    if (z.contains("ratio"))
        pitch.exactRatio = Ratio{z["ratio"].at("n"), z["ratio"].at("d")};
    return pitch;
}
using AdaptiveRecipes=std::vector<std::shared_ptr<const std::string>>;
static json adaptiveJson(const AdaptiveTuning &data) {
    const auto factors=[](const PitchLinkInterval &r) {
        auto a=json::array();
        for(auto f:r.factors)a.push_back(std::to_string(f.numerator)+"/"+std::to_string(f.denominator));
        return a;
    };
    json j={{"enabled",data.enabled},{"locked",data.locked},{"reference",data.manualReference},
            {"ignored",data.ignored},{"offsets",json::array()},{"relations",json::array()}};
    if(data.originalPitch)j["originalPitch"]=pitchJson(*data.originalPitch);
    for(const auto &k:data.offsets)
        j["offsets"].push_back({{"at",beatJson(k.at)},{"cents",k.cents},{"step",k.stepToNext}});
    for(const auto &r:data.relations) {
        json v={{"at",beatJson(r.at)},{"source",r.source},{"ratio",factors(r.interval)},{"sources",r.sources},
                {"anchor",r.anchor},{"common",r.common},{"unresolved",r.unresolved},{"compensated",r.compensated}};
        if(!r.comma.factors.empty())v["comma"]=factors(r.comma);
        if(!r.accumulated.factors.empty())v["accumulated"]=factors(r.accumulated);
        j["relations"].push_back(std::move(v));
    }
    return j;
}
static AdaptiveLayer readAdaptive(const json &j,const AdaptiveRecipes &recipes) {
    const auto array=[](const json &a)->const json &{
        if(!a.is_array() || a.size()>4096)throw std::runtime_error("Invalid adaptive tuning array");
        return a;
    };
    const auto factors=[&](const json &a) {
        PitchLinkInterval ratio;
        for(const auto &v:array(a)) {
            const auto r=parseTuningRatio(v.get<std::string>());
            if(!r)throw std::runtime_error("Invalid adaptive ratio");
            ratio.factors.push_back(*r);
        }
        return ratio;
    };
    auto result=std::make_shared<AdaptiveTuning>();
    if(j.contains("originalPitch"))result->originalPitch=readPitch(j.at("originalPitch"));
    result->enabled=j.at("enabled").get<bool>();
    result->locked=j.at("locked").get<bool>();
    result->manualReference=j.at("reference").get<bool>();
    if(const auto it=j.find("recipe");it!=j.end()) {
        if(!it->is_number_unsigned() || *it>=recipes.size())throw std::runtime_error("Invalid adaptive settings index");
        result->recipe=recipes.at(it->get<std::size_t>());
    }
    result->ignored=array(j.at("ignored")).get<std::vector<std::string>>();
    for(const auto &v:array(j.at("offsets")))
        result->offsets.push_back({readBeat(v.at("at")),v.at("cents").get<double>(),v.at("step").get<bool>()});
    for(const auto &v:array(j.at("relations"))) {
        AdaptiveRelation r;
        r.at=readBeat(v.at("at"));
        r.source=v.at("source").get<std::string>();
        r.interval=factors(v.at("ratio"));
        if(!v.at("sources").is_number_unsigned() || v.at("sources")>8191)
            throw std::runtime_error("Invalid adaptive tuning source");
        r.sources=v.at("sources").get<unsigned>();
        r.anchor=v.at("anchor").get<bool>();
        r.common=v.at("common").get<bool>();
        r.unresolved=v.at("unresolved").get<bool>();
        r.compensated=v.at("compensated").get<bool>();
        if(v.contains("comma"))r.comma=factors(v.at("comma"));
        if(v.contains("accumulated"))r.accumulated=factors(v.at("accumulated"));
        result->relations.push_back(std::move(r));
    }
    return {std::move(result)};
}
static json scaleJson(const TuningScale &scale) {
    json result = {{"mode", scale.mode}, {"name", scale.name}, {"intervals", scale.intervals},
                   {"rootCents", scale.rootCents}};
    if (scale.mode=="edo" && !scale.equalPeriod.empty())result["period"]=scale.equalPeriod;
    if (!scale.periodic()) {
        result["structure"]=scale.structure==ScaleStructure::Finite?"finite":"aperiodic";
        result["pitchIds"]=scale.pitchIds;
        if (scale.partialIds) result["partialIds"]=true;
    }
    if (scale.equalRows)result["equalRows"]=true;
    if (scale.selectedPrimeLimit) {
        result["primeLimit"]=scale.selectedPrimeLimit;
        result["originalRatioIntervals"]=scale.originalRatioIntervals;
    }
    if (scale.keyboardMapping) {
        const auto &m = *scale.keyboardMapping;
        json degrees = json::array();
        for (auto degree : m.degrees)
            degrees.push_back(degree ? json(*degree) : json(nullptr));
        result["keyboardMapping"] = {{"size", m.size}, {"firstKey", m.firstKey},
                                     {"lastKey", m.lastKey}, {"middleKey", m.middleKey},
                                     {"referenceKey", m.referenceKey}, {"referenceHz", m.referenceHz},
                                     {"formalOctave", m.formalOctave}, {"degrees", degrees}};
    }
    return result;
}
static KeyboardMapping readMapping(const json &v) {
    for (auto field : {"size", "firstKey", "lastKey", "middleKey", "referenceKey", "formalOctave"})
        if (!v.at(field).is_number_integer() || v.at(field).get<double>() < -1000000 ||
            v.at(field).get<double>() > 1000000)
            throw std::runtime_error("Invalid keyboard mapping integer");
    KeyboardMapping m;
    m.size = v.at("size");
    m.firstKey = v.at("firstKey");
    m.lastKey = v.at("lastKey");
    m.middleKey = v.at("middleKey");
    m.referenceKey = v.at("referenceKey");
    m.referenceHz = v.at("referenceHz");
    m.formalOctave = v.at("formalOctave");
    if (!v.at("degrees").is_array() || v.at("degrees").size() > 4096)
        throw std::runtime_error("Invalid keyboard mapping entries");
    for (const auto &degree : v.at("degrees")) {
        if (!degree.is_null() &&
            (!degree.is_number_integer() || degree.get<double>() < -1000000 ||
             degree.get<double>() > 1000000))
            throw std::runtime_error("Invalid keyboard mapping integer");
        m.degrees.push_back(degree.is_null() ? std::nullopt : std::optional<int>(degree.get<int>()));
    }
    return m;
}
KeyboardMapping parseMappingFile(const std::string &text) {
    if(text.size()>1024*1024)throw std::runtime_error("Tuning file exceeds 1 MiB");
    const auto start=text.find_first_not_of(" \t\r\n",text.starts_with("\xef\xbb\xbf")?3:0);
    if(start==std::string::npos || text[start]!='{')return parseKeyboardMapping(text);
    try{
        const auto value=json::parse(text);
        auto result=readMapping(value.contains("keyboardMapping")?value.at("keyboardMapping"):value);
        validateKeyboardMapping(result);
        return result;
    }catch(const json::exception &){throw std::runtime_error("Invalid Scala keyboard mapping");}
}
static TuningScale readScale(const json &scale, bool allowKeyboardMapping) {
    TuningScale result{scale.at("mode"), scale.at("name"), scale.at("intervals").get<std::vector<std::string>>(),
                       scale.at("rootCents")};
    result.equalRows=scale.value("equalRows",false);
    if (scale.contains("structure")) {
        const auto &kind=scale.at("structure");
        if (kind=="finite") result.structure=ScaleStructure::Finite;
        else if (kind=="aperiodic") result.structure=ScaleStructure::Aperiodic;
        else throw std::runtime_error("Invalid scale structure.");
        const auto &ids=scale.at("pitchIds");
        if (!ids.is_array() || ids.size()!=result.intervals.size()+1 || ids.size()>maxTuningDegrees)
            throw std::runtime_error("Invalid non-repeating pitch identities.");
        result.pitchIds=ids.get<std::vector<int>>();
        result.partialIds=scale.value("partialIds",false);
        (void)scaleCents(result);
    }
    if (result.mode=="edo" && scale.contains("period"))
        result=withScalePeriod(result,scale.at("period").get<std::string>());
    if (scale.contains("primeLimit")) {
        result.selectedPrimeLimit=scale.at("primeLimit").get<int>();
        const auto &original=scale.at("originalRatioIntervals");
        if (!isTuningPrime(result.selectedPrimeLimit) || result.selectedPrimeLimit>maxRatioPresetPrime ||
            !original.is_array() || original.empty() || original.size()>maxTuningDegrees)
            throw std::runtime_error("Invalid saved prime limit");
        result.originalRatioIntervals=original.get<std::vector<std::string>>();
    }
    if (allowKeyboardMapping && scale.contains("keyboardMapping")) {
        result.keyboardMapping = readMapping(scale.at("keyboardMapping"));
    }
    return result;
}
static PatternPitchGrid readPitchGrid(const json &grid, bool allowKeyboardMapping) {
    const auto &edo = grid.at("edo");
    const auto &scale = grid.at("scale");
    const auto &intervals = scale.at("intervals");
    if (!edo.is_number_integer() || edo < 1 || edo > maxTuningDegrees ||
        !intervals.is_array() || intervals.size() > maxTuningDegrees ||
        (!allowKeyboardMapping && scale.contains("keyboardMapping")))
        throw std::runtime_error("Invalid saved pitch grid");
    return {readScale(scale, allowKeyboardMapping), edo.get<int>()};
}
static constexpr int noteStyleProjectVersion=51;
static constexpr int markerProjectVersion=52;
static constexpr int sf2ToneProjectVersion=53;
static constexpr int noteVolumeProjectVersion=54;
static constexpr int automationShapeProjectVersion=55;
static constexpr int emptyTracksProjectVersion=56;
static constexpr int sharedPatternsProjectVersion=57;
static constexpr int clipSlicesProjectVersion=58;
static constexpr int samplerPlaybackRateProjectVersion=59;
static constexpr int linkedAutomationProjectVersion=60;
static constexpr int builtinEffectAutomationProjectVersion=61;
static constexpr int placedAutomationProjectVersion=62;
static constexpr int arrangementTrackProjectVersion=63;
static constexpr int automationToolsProjectVersion=64;
static constexpr int automationPlaylistProjectVersion=65;
static constexpr int detachedAutomationProjectVersion=66;
static constexpr int rackGroupsProjectVersion=67;
static constexpr int markerSnapProjectVersion=68;
static constexpr int audioClipSettingsProjectVersion=69;
static constexpr int audioClipChannelProjectVersion=70;
static constexpr int rasterExtendedVolumeProjectVersion=71;
static constexpr int mixerBoostProjectVersion=72;
static constexpr int extendedEqProjectVersion=73;
static constexpr int expandedRasterProjectVersion=74;
static constexpr int instrumentKeyLabelsProjectVersion=75;
static constexpr int hiddenKeyPitchNameProjectVersion=76;
static constexpr int notePanProjectVersion=77;
static constexpr int reducedEqProjectVersion=78;
static constexpr int markerTemperamentProjectVersion=79;
static constexpr int chordAnnotationProjectVersion=80;
static constexpr int midiTuningProjectVersion=81;
static constexpr int indexedMeasuredChordProjectVersion=82;
static constexpr int noteSlideProjectVersion=83;
static constexpr int tunedKeyLabelsProjectVersion=84;
static constexpr int keyboardFallbackProjectVersion=85;
static constexpr int markerKeyboardProjectVersion=86;
static constexpr int markerKeyboardReferenceProjectVersion=87;
static constexpr int pedalAutomationProjectVersion=88;
static constexpr int linkedNoteRatioProjectVersion=89;
static constexpr int extensionSettingsProjectVersion=90;
static constexpr int pitchLinkProjectVersion=91;
static constexpr int pitchLinkEndpointsProjectVersion=92;
static constexpr int scaleSettingsProjectVersion=93;
static constexpr int adaptiveProjectVersion=94;
static constexpr int adaptiveBaseVersion=95;
static constexpr int keyboardOriginProjectVersion=96;
static constexpr int hostPitchProjectVersion=97;
static constexpr int drumKitProjectVersion=98;
static constexpr int automationSectionProjectVersion=99;
static constexpr int tonnetzProjectVersion=100;
static constexpr int newestProjectVersion=subgroupVersion;
static void saveScaleSettings(json &owner,const ScaleAppearance &appearance,
                              const std::optional<ScaleBuildSource> &source) {
    if (hasScaleAppearance(appearance)) owner["scaleAppearance"]=scaleAppearanceData(appearance);
    if (source) owner["scaleBuildSource"]={{"method",source->method},{"preset",source->preset},
        {"inputs",source->inputs},{"usePresetRoot",source->usePresetRoot}};
}
static void readScaleSettings(const json &owner,const PatternPitchGrid *grid,ScaleAppearance &appearance,
                              std::optional<ScaleBuildSource> &source) {
    if (owner.contains("scaleAppearance")) appearance=readScaleAppearance(owner.at("scaleAppearance"),grid);
    if (const auto it=owner.find("scaleBuildSource");it!=owner.end())
        source=ScaleBuildSource{it->at("method").get<std::string>(),it->at("preset").get<std::string>(),
                                it->at("inputs").get<std::vector<std::string>>(),it->value("usePresetRoot",false)};
}
static bool requiresScaleSettingsVersion(const Document &d) {
    const auto custom=[](const std::optional<PatternPitchGrid> &grid) {
        return grid && (!grid->scale.periodic() || !grid->scale.equalPeriod.empty());
    };
    if (!d.tuning.periodic() || !d.tuning.equalPeriod.empty() || d.scaleBuildSource || hasScaleAppearance(d.appearance.get())) return true;
    for (const auto &p:d.patterns)
        if (p.scaleBuildSource || hasScaleAppearance(p.appearance.get()) || custom(p.pitchGrid) ||
            (p.midiTuning && custom(p.midiTuning->grid))) return true;
    return std::ranges::any_of(d.markers,[&](const Marker &m){return custom(m.scaleGrid);});
}
static bool usesMixerBoost(const Document &d){
    return d.masterGain>2 || std::ranges::any_of(d.mixer,[](const MixerStrip &strip){return strip.gain>2;});
}
static int requiredProjectVersion(const Document &d){
    const auto newRecipe=[](const auto &source){return source && source->method=="Custom JI generator" && source->inputs.size()>17;};
    if(!d.tonnetz.valBasis.empty() || !d.appearance.get().wartBasis.empty() || newRecipe(d.scaleBuildSource) ||
       std::ranges::any_of(d.intervalMappings,[](const auto &m){return !m.subgroup.empty();}) ||
       std::ranges::any_of(d.patterns,[&](const auto &p){return !p.appearance.get().wartBasis.empty() || newRecipe(p.scaleBuildSource);}) ||
       std::ranges::any_of(d.markers,[&](const auto &m){return !m.appearance.wartBasis.empty() || newRecipe(m.scaleBuildSource) ||
            !m.mapping.get().snap.subgroupSubset.empty();}))return subgroupVersion;
    if(std::ranges::any_of(d.intervalMappings,[](const auto &m){return m.constraints.has_value();}) ||
       std::ranges::any_of(d.patterns,hasFjs))return notationVersion;
    if(hasIntervalMappings(d)) {
        for(const auto &m:d.intervalMappings)if(!m.rankRatios.empty())return rankMappingVersion;
        for(const auto &mark:d.markers)if(mark.mapping.get().followRankGenerator) {
            const auto *m=findMapping(d,mark.mapping.get().scheme);
            if(m && m->generators.size()>2)return rankMappingVersion;
        }
        return intervalMappingVersion;
    }
    if(d.tonnetz!=TonnetzView{})return tonnetzProjectVersion;
    for(const auto &lane:d.automation)
        if(std::ranges::any_of(lane.points,[](const auto &point){return bool(point.section);}))
            return automationSectionProjectVersion;
    if(std::ranges::any_of(d.channels,[](const Channel &c){return c.kind=="drumpad";}))
        return drumKitProjectVersion;
    if(std::ranges::any_of(d.channels,[](const Channel &c){return isPluginKind(c.kind) && hasHostPitch(c.pluginState);}))
        return hostPitchProjectVersion;
    if(std::ranges::any_of(d.patterns,[](const Pattern &p){return p.keyboardOrigin.has_value();}))
        return keyboardOriginProjectVersion;
    bool adaptive=false;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.adaptive) {
        if(n.adaptive->originalPitch)return adaptiveBaseVersion;
        adaptive=true;
    }
    if(adaptive)return adaptiveProjectVersion;
    // Older readers would silently replace custom equal divisions with EDO.
    if(requiresScaleSettingsVersion(d))return scaleSettingsProjectVersion;
    for(const auto &pattern:d.patterns)
        for(const auto &note:pattern.notes)
            if(std::ranges::any_of(note.pitchLinks,[](const PitchLink &link) {
                return link.endpoints.sourceTail || link.endpoints.targetTail;
            }))return pitchLinkEndpointsProjectVersion;
    if(std::ranges::any_of(d.patterns,hasPitchLinks))return pitchLinkProjectVersion;
    if(!d.extensionSettings.empty())return extensionSettingsProjectVersion;
    for(const auto &p:d.patterns)
        if(std::ranges::any_of(p.notes,[](const Note &n){return !n.diagramRatio.empty();}))
            return linkedNoteRatioProjectVersion;
    if(std::ranges::any_of(d.automation,[](const AutomationLane &lane){return pedalAutomationTarget(lane.parameter)!=nullptr;}))
        return pedalAutomationProjectVersion;
    if(std::ranges::any_of(d.markers,[](const Marker &marker){return marker.keyboardReferenceEdo!=0;}))
        return markerKeyboardReferenceProjectVersion;
    if(std::ranges::any_of(d.markers,[](const Marker &marker) {
        return marker.keyboardMode!=MarkerKeyboardMode::Automatic || marker.keyboardLayout.has_value();
    }))return markerKeyboardProjectVersion;
    if(std::ranges::any_of(d.patterns,[](const Pattern &pattern){return pattern.keyboardFallback.has_value();}))
        return keyboardFallbackProjectVersion;
    if(std::ranges::any_of(d.channels,[](const Channel &channel){return !channel.tunedKeyLabels.empty();}))
        return tunedKeyLabelsProjectVersion;
    for (const auto &pattern : d.patterns)
        if (std::ranges::any_of(pattern.notes, [](const Note &note) {return note.slide.has_value();}))
            return noteSlideProjectVersion;
    if (std::ranges::any_of(d.chordAnnotations,[](const auto &entry) {
        const auto &annotation=entry.second;
        return annotation.native && annotation.native->continuous &&
            annotation.label.find('(')!=std::string::npos;
    })) return indexedMeasuredChordProjectVersion;
    if (std::ranges::any_of(d.patterns,[](const Pattern &p){return p.midiTuning.has_value();}))
        return midiTuningProjectVersion;
    if (!d.chordAnnotations.empty()) return chordAnnotationProjectVersion;
    if (std::ranges::any_of(d.markers, [](const Marker &marker) {return !marker.scaleTemperament.empty();}))
        return markerTemperamentProjectVersion;
    if (std::ranges::any_of(d.mixer, [](const MixerStrip &strip) {return strip.eqBandCount < defaultEqBands;}))
        return reducedEqProjectVersion;
    for (const auto &pattern : d.patterns)
        if (std::ranges::any_of(pattern.notes, [](const Note &note) {return note.pan != 0.;}))
            return notePanProjectVersion;
    if (std::ranges::any_of(d.channels, [](const Channel &channel) {return hidesPitchName(channel.keyLabels);}))
        return hiddenKeyPitchNameProjectVersion;
    if (std::ranges::any_of(d.channels, [](const Channel &channel) {return !channel.keyLabels.empty();}))
        return instrumentKeyLabelsProjectVersion;
    if (std::ranges::any_of(d.channels, [](const Channel &channel) {
        return channel.kind == "raster" && usesExpandedRasterParameters(readRasterSettings(channel.pluginState));
    })) return expandedRasterProjectVersion;
    if (std::ranges::any_of(d.mixer, [](const MixerStrip &strip) {return strip.eqBandCount > defaultEqBands;}))
        return extendedEqProjectVersion;
    if(usesMixerBoost(d))return mixerBoostProjectVersion;
    if(std::ranges::any_of(d.channels,[](const Channel &channel){
        return channel.kind=="raster" && readRasterSettings(channel.pluginState).volume>RasterSettings::nativeMaxVolume;
    }))return rasterExtendedVolumeProjectVersion;
    if(std::ranges::any_of(d.patterns,[](const Pattern &pattern){
        return pattern.audioClip && !pattern.audioClip->channelId.empty();
    }))return audioClipChannelProjectVersion;
    if(std::ranges::any_of(d.patterns, [](const Pattern &pattern){return pattern.audioClip.has_value();}) ||
       std::ranges::any_of(d.channels, [](const Channel &channel){return channel.sampler.processing!=SampleProcessing{};}))
        return audioClipSettingsProjectVersion;
    if(d.explicitPitchSnapTuning || std::ranges::any_of(d.markers, &Marker::scaleSnap) ||
       std::ranges::any_of(d.patterns, [](const Pattern &p) {return p.pitchGrid && p.pitchGrid->allowMarkerSnap;}))
        return markerSnapProjectVersion;
    if(!d.rackGroups.empty() || d.tempo.size() > 128)return rackGroupsProjectVersion;
    if(d.tempoOutsideArrangement || std::ranges::any_of(d.automation, &AutomationLane::outsideArrangement))
        return detachedAutomationProjectVersion;
    if(!d.automationClipOrder.empty() || !d.tempoAutomationEnabled)return automationPlaylistProjectVersion;
    if(d.tempoAutomationColor || std::ranges::any_of(d.automation,[](const AutomationLane &lane) {
        const auto target = builtinEffectTarget(lane.parameter);
        return lane.clipColor.has_value() ||
            (target && target->parameter >= BuiltinEffectParameter::CompressorEnabled);
    }))return automationToolsProjectVersion;
    if(!d.arrangementTracks.empty() || !d.arrangementSoloRows.empty() || std::ranges::any_of(d.patterns,[](const Pattern &pattern) {
        return pattern.clipColor.has_value();
    }))return arrangementTrackProjectVersion;
    if(d.tempoAutomationRow || std::ranges::any_of(d.automation,[](const AutomationLane &lane) {
        return lane.arrangementRow.has_value();
    }))return placedAutomationProjectVersion;
    if(std::ranges::any_of(d.automation,[](const auto &lane){return builtinEffectTarget(lane.parameter).has_value();}))
        return builtinEffectAutomationProjectVersion;
    if(!d.tempoAutomationName.empty() || std::ranges::any_of(d.automation,[](const AutomationLane &lane){
        return !lane.anchorPatternId.empty() || !lane.anchorClipId.empty() || !lane.name.empty();
    }))
        return linkedAutomationProjectVersion;
    if(std::ranges::any_of(d.channels,[](const Channel &channel){return channel.sampler.playbackRate!=1.;}))
        return samplerPlaybackRateProjectVersion;
    if (std::ranges::any_of(d.clips,[](const auto &clip){return !clip.sliceGroup.empty() || clip.repeatPhase.numerator;}))
        return clipSlicesProjectVersion;
    if (std::ranges::any_of(d.patterns, &Pattern::arrangementOnly) || std::ranges::any_of(d.clips, &Clip::channelScoped))
        return sharedPatternsProjectVersion;
    if (d.channels.empty()) return emptyTracksProjectVersion;
    if (std::ranges::any_of(d.tempo, [](const auto &point) { return point.shape != AutomationShape::Inherit; }))
        return automationShapeProjectVersion;
    for (const auto &lane : d.automation)
        if (std::ranges::any_of(lane.points, [](const auto &point) { return point.shape != AutomationShape::Inherit; }))
            return automationShapeProjectVersion;
    for (const auto &lane : d.automation)
        if (mixerFaderTarget(lane.parameter)) return noteVolumeProjectVersion;
    for(const auto &pattern:d.patterns)for(const auto &note:pattern.notes)if(!note.volumeCurve.empty())return noteVolumeProjectVersion;
    for(const auto &channel : d.channels)if(channel.sf2Tone!=Sf2ToneSettings{})return sf2ToneProjectVersion;
    for(const auto &channel : d.channels)if(channel.arrangementColor)return markerProjectVersion;
    for (const auto &m : d.markers)
        if (!m.arrangementGlobal() || m.type == "scale" || !std::has_single_bit(unsigned(m.denominator)))
            return markerProjectVersion;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.noteColor || n.muted)return noteStyleProjectVersion;
    for(const auto &p:d.patterns)if(p.pitchGrid)return 50;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.mpeMember)return 49;
    for(const auto &c:d.channels)if(!c.vst3OutputIdentities.empty())return 48;
    for(const auto &p:d.patterns)if(!p.masterExpression.empty())return 47;
    for(const auto &p:d.patterns)if(!p.masterPitch.empty())return 46;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.midiKeyRelease && n.midiKeyRelease->logicalEndAnchor)return 45;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.midiKeyRelease)return 44;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.midiOffOrder && !n.midiOrder)return 43;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.midiOffOrder)return 42;
    for(const auto &c:d.channels)if(c.sampler.tempoSync || c.sampler.sourceBpm!=120 || c.sampler.tempoVoices!=8)return 41;
    for(const auto &c:d.channels)if(c.kind=="additive")return 40;
    if(!d.spectralMasks.empty())return 39;
    for(const auto &p:d.patterns)if(!p.pluginInputStates.empty())return 38;
    for(const auto &p:d.patterns)if(!p.midiSysEx.empty())return 37;
    if(!d.audioComps.empty())return 36;
    for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.sampleOffsetSeconds)return 35;
    for(const auto &c:d.channels)if(c.recordedTakes)return 34;
    for(const auto &p:d.patterns){if(!p.midiCaptureId.empty())return 33;for(const auto &e:p.midiControls)if(e.order)return 33;for(const auto &n:p.notes)if(n.midiOrder)return 33;}
    for(const auto &p:d.patterns)for(const auto &event:p.midiControls)if(event.kind==MidiControlKind::ProgramChange)return 33;
    int rasterVersion=0;for(const auto &c:d.channels)if(c.kind=="raster" && !c.pluginState.empty()){const auto s=readRasterSettings(c.pluginState);rasterVersion=std::max(rasterVersion,s.intervalDivisions!=12?32:(s.sequence || s.namedPreset>=0)?31:s.customTones?30:29);}
    if(rasterVersion)return rasterVersion;
    for(const auto &p:d.patterns){if(!p.midiControls.empty())return 28;for(const auto &n:p.notes)if(n.midiChannel)return 28;}
    return 27;
}
nlohmann::json projectData(const Document &d, bool currentSchema) {
    validate(d);
    if(hasIntervalMappings(d))validateResolvedLinks(d);
    json j = {{"formatVersion", currentSchema ? newestProjectVersion : requiredProjectVersion(d)},
              {"bpm", d.bpm},
              {"referenceHz", d.referenceHz},
              {"masterGain", d.masterGain},
              {"edo", d.edo},
              {"timeSnap", d.timeSnap},
              {"pitchSnap", d.pitchSnap},
              {"channels", json::array()},
              {"patterns", json::array()},
              {"clips", json::array()},
              {"markers", json::array()}};
    if(!d.audioComps.empty()){
        j["audioComps"]=json::array();
        for(const auto &comp:d.audioComps){
            json value={{"id",comp.id},{"name",comp.name},{"channelId",comp.channelId},{"patternId",comp.patternId},{"noteId",comp.noteId},{"at",beatJson(comp.at)},{"rate",comp.rate},{"frames",comp.frames},{"fadeMs",comp.fadeMs},{"equalPower",comp.equalPower},{"fadeEdges",comp.fadeEdges},{"muteOriginals",comp.muteOriginals},{"muteChannels",comp.muteChannels},{"takes",json::array()},{"sections",json::array()}};
            for(const auto &t:comp.takes)value["takes"].push_back({{"id",t.id},{"name",t.name},{"asset",t.asset},{"rate",t.rate},{"firstFrame",t.firstFrame},{"frames",t.frames},{"timelineSeconds",t.timelineSeconds}});
            for(const auto &r:comp.sections)value["sections"].push_back({{"id",r.id},{"takeId",r.takeId},{"first",r.first},{"end",r.end},{"source",r.source},{"gain",r.gain}});
            j["audioComps"].push_back(std::move(value));
        }
    }
    if(!d.spectralMasks.empty()){
        j["spectralMasks"]=json::array();
        for(const auto &mask:d.spectralMasks){const auto &g=mask.grid;json runs=json::array();
            for(std::size_t at=0;at<g.gain.size();){auto end=at+1;while(end<g.gain.size() && g.gain[end]==g.gain[at])++end;runs.push_back({end-at,g.gain[at]});at=end;}
            j["spectralMasks"].push_back({{"id",mask.id},{"asset",mask.asset},{"fingerprint",mask.fingerprint},{"sourceRate",mask.sourceRate},{"sourceFrames",mask.sourceFrames},{"fftSize",mask.fftSize},{"startSeconds",mask.startSeconds},{"width",g.width},{"height",g.height},{"durationSeconds",g.durationSeconds},{"minimumHz",g.minimumHz},{"maximumHz",g.maximumHz},{"gainRuns",std::move(runs)}});
        }
    }
    j["tempo"] = json::array();
    for (auto &point : d.tempo) {
        json entry{{"id", point.id}, {"at", beatJson(point.at)}, {"bpm", point.bpm}, {"linearToNext", point.linearToNext}};
        if (point.shape != AutomationShape::Inherit) entry["shape"] = unsigned(point.shape);
        j["tempo"].push_back(std::move(entry));
    }
    j["automation"] = json::array();
    if(!d.automationClipOrder.empty())j["automationClipOrder"]=d.automationClipOrder;
    if(!d.tempoAutomationName.empty())j["tempoAutomationName"]=d.tempoAutomationName;
    if(d.tonnetz!=TonnetzView{}) {
        const auto &v=d.tonnetz;
        j["tonnetz"]={{"enabled",v.enabled},{"edo",v.edo},{"note",v.note},{"octave",v.octave},
                      {"notation",v.notation},{"offset",v.offset},{"tolerance",v.tolerance},
                      {"showAxes",v.showAxes},{"showStats",v.showStats}};
        if(v.valMode) {
            constexpr std::array names{"marker","patent","wart","custom"};
            j["tonnetz"]["valMode"]=names.at(std::size_t(*v.valMode));
            if(!v.valBasis.empty())j["tonnetz"]["valBasis"]=v.valBasis;
            if(!v.basisWarts.empty())j["tonnetz"]["basisWarts"]=v.basisWarts;
            if(v.hasValInput())j["tonnetz"]["valText"]=v.valText;
        }
    }
    saveIntervalMappings(j,d);
    if (!d.chordAnnotations.empty()) {
        auto &saved = j["chordAnnotations"] = json::object();
        for (const auto &[key, value] : d.chordAnnotations) {
            saved[key] = {{"identity",value.identity},{"rootVoice",value.rootVoice},{"label",value.label}};
            if (value.native) {
                const auto &native = *value.native;
                auto &shape = saved[key]["native"] = {{"root",native.root},{"rootCents",native.rootCents},
                    {"globalCents",native.globalCents},{"continuous",native.continuous},{"voices",json::array()}};
                for (const auto &voice : native.voices) shape["voices"].push_back({voice.degree,voice.cents});
            }
        }
    }
    if(d.tempoAutomationColor)j["tempoAutomationColor"]=*d.tempoAutomationColor;
    if(d.tempoOutsideArrangement)j["tempoOutsideArrangement"]=true;
    if(!d.tempoAutomationEnabled)j["tempoAutomationEnabled"]=false;
    if(d.tempoAutomationRow)j["tempoAutomationRow"]=*d.tempoAutomationRow;
    if(!d.arrangementTracks.empty()) {
        auto &tracks=j["arrangementTracks"]=json::array();
        for(const auto &[row,track] : d.arrangementTracks) {
            json item={{"row",row}};
            if(!track.name.empty())item["name"]=track.name;
            if(track.color)item["rgb"]=*track.color;
            if(track.automaticColor)item["automaticColor"]=true;
            if(track.icon!=ArrangementTrackIcon::Automatic)item["icon"]=unsigned(track.icon);
            if(track.muted)item["muted"]=true;
            if(track.hideReferenceNotes)item["hideReferenceNotes"]=true;
            tracks.push_back(std::move(item));
        }
    }
    if(d.arrangementSoloRows.size()==1)j["arrangementSoloRow"]=*d.arrangementSoloRows.begin();
    else if(!d.arrangementSoloRows.empty())j["arrangementSoloRows"]=d.arrangementSoloRows;
    for (auto &lane : d.automation) {
        json points = json::array();
        for (auto &p : lane.points) {
            json entry{{"id", p.id}, {"at", beatJson(p.at)}, {"value", p.value}};
            if (p.shape != AutomationShape::Inherit) entry["shape"] = unsigned(p.shape);
            if (p.section) {
                const auto &s=*p.section;
                entry["shapeSection"]={s.begin,s.end,s.from,s.to};
            }
            points.push_back(std::move(entry));
        }
        j["automation"].push_back({{"id", lane.id},
                                   {"channelId", lane.channelId},
                                   {"parameter", lane.parameter},
                                   {"enabled", lane.enabled},
                                   {"step", lane.step},
                                   {"points", points}});
        if(!lane.anchorPatternId.empty())j["automation"].back()["anchorPatternId"]=lane.anchorPatternId;
        if(!lane.anchorClipId.empty())j["automation"].back()["anchorClipId"]=lane.anchorClipId;
        if(lane.outsideArrangement)j["automation"].back()["outsideArrangement"]=true;
        if(lane.arrangementRow)j["automation"].back()["arrangementRow"]=*lane.arrangementRow;
        if(!lane.name.empty())j["automation"].back()["name"]=lane.name;
        if(lane.clipColor)j["automation"].back()["clipColor"]=*lane.clipColor;
    }
    j["loopRange"] = d.loopRange;
    j["loopStart"] = beatJson(d.loopStart);
    j["loopEnd"] = beatJson(d.loopEnd);
    j["tuning"] = scaleJson(d.tuning);
    saveScaleSettings(j["tuning"],d.appearance.get(),d.scaleBuildSource);
    j["mixer"] = json::array();
    for (auto &m : d.mixer) {
        json eq = json::array();
        for (auto &b : std::span(m.eq).first(m.eqBandCount))
            eq.push_back({{"hz", b.hz}, {"gainDb", b.gainDb}, {"q", b.q}});
        json effects = json::array();
        for (auto &fx : m.effects){
            json inputs=json::array();for(const auto &route:fx.inputRoutes)inputs.push_back({{"input",route.input},{"source",route.source},{"stableId",route.stableId}});
            effects.push_back({{"id", fx.id},
                               {"asset", fx.asset},
                               {"state", fx.state},
                               {"index", fx.index},
                               {"enabled", fx.enabled},{"inputRoutes",inputs}});
        }
        j["mixer"].push_back({{"effects", effects},
                              {"gain", m.gain},
                              {"pan", m.pan},
                              {"muted", m.muted},
                              {"solo", m.solo},
                              {"reverbEnabled", m.reverbEnabled},
                              {"limiterEnabled", m.limiterEnabled},
                              {"reverbMix", m.reverbMix},
                              {"reverbRoomMs", m.reverbRoomMs},
                              {"reverbRt60", m.reverbRt60},
                              {"reverbPreDelayMs", m.reverbPreDelayMs},
                              {"reverbLowCutHz", m.reverbLowCutHz},
                              {"reverbHighCutHz", m.reverbHighCutHz},
                              {"reverbDamping", m.reverbDamping},
                              {"reverbDetune", m.reverbDetune},
                              {"reverbEarly", m.reverbEarly},
                              {"limiterCeilingDb", m.limiterCeilingDb},
                              {"limiterLookaheadMs", m.limiterLookaheadMs},
                              {"limiterReleaseMs", m.limiterReleaseMs},
                              {"limiterDriveDb", m.limiterDriveDb},
                              {"delayEnabled", m.delayEnabled},
                              {"delayMs", m.delayMs},
                              {"delayFeedback", m.delayFeedback},
                              {"delayMix", m.delayMix},
                              {"eqEnabled", m.eqEnabled},
                              {"eq", eq},
                              {"compressorEnabled", m.compressorEnabled},
                              {"thresholdDb", m.thresholdDb},
                              {"ratio", m.ratio},
                              {"attackMs", m.attackMs},
                              {"releaseMs", m.releaseMs},
                              {"sidechain", m.sidechain}});
    }
    if(currentSchema || !d.extensionSettings.empty()) {
        auto &settings=j["extensionSettings"]=json::object();
        for(const auto &[id,data]:d.extensionSettings)settings[id]=json::parse(data);
    }
    if(d.explicitPitchSnapTuning)j["explicitPitchSnapTuning"]=true;
    if(!d.rackGroups.empty())j["rackGroups"]=d.rackGroups;
    for (auto &c : d.channels) {
        j["channels"].push_back({{"id", c.id},
                                 {"name", c.name},
                                 {"kind", c.kind},
                                 {"asset", c.asset},
                                 {"bank", c.bank},
                                 {"preset", c.preset},
                                 {"mixer", c.mixer},
                                 {"gain", c.gain},
                                 {"pan", c.pan},
                                 {"muted", c.muted},
                                 {"solo", c.solo},
                                 {"pluginState", c.pluginState},
                                 {"pluginOutputRoutes",c.pluginOutputRoutes},
                                 {"pluginOutputIds",c.pluginOutputIds},
                                 {"sampler",
                                  {{"rootHz", c.sampler.rootHz},
                                   {"startSeconds", c.sampler.startSeconds},
                                   {"endSeconds", c.sampler.endSeconds},
                                   {"fineCents", c.sampler.fineCents},
                                   {"attack", c.sampler.attack},
                                   {"decay", c.sampler.decay},
                                   {"sustain", c.sampler.sustain},
                                   {"release", c.sampler.release},
                                   {"loop", c.sampler.loop},
                                   {"reverse", c.sampler.reverse},
                                   {"resamplingQuality", c.sampler.resamplingQuality},{"tempoSync",c.sampler.tempoSync},{"sourceBpm",c.sampler.sourceBpm},{"tempoVoices",c.sampler.tempoVoices}}}});
        if(!c.rackGroup.empty())j["channels"].back()["rackGroup"]=c.rackGroup;
        if(isPluginKind(c.kind) && c.autoPluginPitch)j["channels"].back()["autoPluginPitch"]=true;
        if (!c.keyLabels.empty()) j["channels"].back()["keyLabels"] = keyLabelsJson(c.keyLabels);
        if (!c.tunedKeyLabels.empty()) j["channels"].back()["tunedKeyLabels"] = keyLabelsJson(c.tunedKeyLabels);
        if(c.arrangementColor)j["channels"].back()["arrangementColor"] = c.arrangementColor;
        if(c.sampler.playbackRate!=1.)j["channels"].back()["sampler"]["playbackRate"]=c.sampler.playbackRate;
        const auto &processing=c.sampler.processing;
        if(processing!=SampleProcessing{})j["channels"].back()["sampler"]["processing"]={
            {"removeDc",processing.removeDc},{"normalize",processing.normalize},
            {"invertPolarity",processing.invertPolarity},{"swapStereo",processing.swapStereo}};
        if(c.sf2Tone!=Sf2ToneSettings{})j["channels"].back()["sf2Tone"]=c.sf2Tone.values;
        if(!c.vst3OutputIdentities.empty()){
            auto &ports=j["channels"].back()["vst3OutputIdentities"]=json::array();
            for(const auto &port:c.vst3OutputIdentities)
                ports.push_back({{"name",port.name},{"channels",port.channels},{"main",port.main}});
        }
        if(c.recordedTakes){
            const auto &g=*c.recordedTakes;
            json saved={{"id",g.id},{"patternId",g.patternId},{"noteId",g.noteId},{"rate",g.rate},{"selected",g.selected},
                        {"sourceFrames",g.sourceFrames},{"at",beatJson(g.at)},{"length",beatJson(g.length)},{"regions",json::array()}};
            for(const auto &r:g.regions)saved["regions"].push_back({{"id",r.id},{"firstFrame",r.firstFrame},{"frames",r.frames},{"pass",r.pass},{"offset",beatJson(r.offset)},{"length",beatJson(r.length)}});
            j["channels"].back()["recordedTakes"]=std::move(saved);
        }
    }
    for (auto &p : d.patterns) {
        validateAdaptive(p,d.referenceHz);
        std::map<std::string_view,std::size_t> recipes;
        json jp = {{"id", p.id}, {"name", p.name}, {"notes", json::array()}};
        saveFjs(jp,p);
        if (p.arrangementOnly) jp["arrangementOnly"] = true;
        if(p.clipColor)jp["clipColor"]=*p.clipColor;
        if(p.audioClip){
            jp["audioClip"]={{"group",p.audioClip->group},{"icon",p.audioClip->icon},{"cutSelf",p.audioClip->cutSelf}};
            if(!p.audioClip->channelId.empty())jp["audioClip"]["channelId"]=p.audioClip->channelId;
        }
        if (p.pitchGrid) {
            jp["pitchGrid"] = {{"scale", scaleJson(p.pitchGrid->scale)}, {"edo", p.pitchGrid->edo}};
            saveScaleSettings(jp["pitchGrid"],p.appearance.get(),p.scaleBuildSource);
            if(p.pitchGrid->allowMarkerSnap)jp["pitchGrid"]["allowMarkerSnap"]=true;
        }
        if(p.keyboardFallback)jp["keyboardEdo"]=p.keyboardFallback->edo;
        if(p.keyboardOrigin)jp["keyboardOrigin"]=keyboardOriginData(*p.keyboardOrigin);
        if (p.midiTuning) {
            const auto &grid = p.midiTuning->grid;
            jp["midiTuning"] = grid ? json{{"scale",scaleJson(grid->scale)},{"edo",grid->edo}} : json(nullptr);
        }
        if(!p.midiCaptureId.empty())jp["midiCaptureId"]=p.midiCaptureId;
        if(!p.pluginInputStates.empty()){
            jp["pluginInputStates"]=json::array();
            for(const auto &s:p.pluginInputStates){
                json state={{"channelId",s.channelId},{"sourceKind",s.sourceKind},{"sourceAsset",s.sourceAsset},
                    {"sourceIndex",s.sourceIndex},{"origin",s.origin},{"controls",json::array()}};
                for(const auto &c:s.controls){using Kind=Pattern::PluginInputControl::Kind;
                    state["controls"].push_back({{"kind",c.kind==Kind::Controller?"controller":c.kind==Kind::Program?"program":"parameter"},
                        {"channel",c.channel},{"number",c.number},{"value",c.value}});}
                jp["pluginInputStates"].push_back(std::move(state));
            }
        }
        if(!p.midiSysEx.empty()){
            jp["midiSysEx"]=json::array();
            for(const auto &e:p.midiSysEx){json saved={{"id",e.id},{"at",beatJson(e.at)},{"channelId",e.channelId},{"bytes",encodeSysEx(e.bytes)}};
                if(e.order){saved["order"]=e.order;saved["orderAt"]=beatJson(e.orderAt);}jp["midiSysEx"].push_back(std::move(saved));}
        }
        if(!p.masterExpression.empty()){
            jp["masterExpression"]=json::array();
            for(const auto &e:p.masterExpression)jp["masterExpression"].push_back({{"id",e.id},{"at",beatJson(e.at)},{"channelId",e.channelId},{"midiChannel",e.midiChannel},{"value",e.value},{"brightness",e.brightness}});
        }
        if(!p.masterPitch.empty()){
            jp["masterPitch"]=json::array();
            for(const auto &e:p.masterPitch)jp["masterPitch"].push_back({{"id",e.id},{"at",beatJson(e.at)},{"channelId",e.channelId},{"midiChannel",e.midiChannel},{"cents",e.cents}});
        }
        if(!p.midiControls.empty()){
            jp["midiControls"]=json::array();
            for(const auto &c:p.midiControls){json event={{"id",c.id},{"at",beatJson(c.at)},{"channelId",c.channelId},{"midiChannel",c.midiChannel},{"controller",c.controller},{"value",c.value},{"consumed",c.consumed}};
                if(c.kind==MidiControlKind::ProgramChange)event["kind"]="programChange";
                if(c.order){event["order"]=c.order;event["orderAt"]=beatJson(c.orderAt);}
                jp["midiControls"].push_back(std::move(event));}
        }
        for (auto &n : p.notes) {
            const auto pitch=pitchJson(n.pitch);
            jp["notes"].push_back({{"id", n.id},
                                   {"start", beatJson(n.start)},
                                   {"duration", beatJson(n.duration)},
                                   {"pitch", pitch},
                                   {"velocity", n.velocity},
                                   {"glideCents", n.glideCents},
                                   {"glideBeats", n.glideBeats},
                                   {"channelId", n.channelId}});
            if(n.noteColor)jp["notes"].back()["noteColor"]=n.noteColor;
            if(n.pan != 0.)jp["notes"].back()["pan"]=n.pan;
            if(n.muted)jp["notes"].back()["muted"]=true;
            if (n.slide) jp["notes"].back()["slide"]={{"target",n.slide->target},{"shape",unsigned(n.slide->shape)}};
            if(n.adaptive) {
                auto data=adaptiveJson(*n.adaptive.data);
                if(const auto &recipe=n.adaptive->recipe) {
                    const auto [it,added]=recipes.emplace(*recipe,recipes.size());
                    if(added)jp["adaptiveSettings"].push_back(json::parse(*recipe));
                    data["recipe"]=it->second;
                }
                jp["notes"].back()["adaptiveJI"]=std::move(data);
            }
            if(n.pitchLinkAnchor)jp["notes"].back()["pitchLinkAnchor"]=true;
            if(!n.pitchLinks.empty()) {
                auto &links=jp["notes"].back()["pitchLinks"]=json::array();
                for(const auto &link:n.pitchLinks) {
                    auto factors=json::array();
                    for(const auto factor:link.interval.factors)
                        factors.push_back({{"n",std::max(factor.numerator,factor.denominator)},
                                           {"d",std::min(factor.numerator,factor.denominator)},
                                           {"down",factor.numerator<factor.denominator ||
                                                   (factor.numerator==factor.denominator && link.interval.downAtUnison)}});
                    links.push_back({{"source",link.source},{"target",n.id},{"factors",std::move(factors)},
                                     {"cents",std::abs(link.interval.cents)},{"down",link.interval.cents<0. ||
                                       (link.interval.factors.empty() && link.interval.downAtUnison)}});
                    if(link.nominal)saveNominalLink(links.back(),*link.nominal);
                    if(link.arrowColor)links.back()["arrowColor"]=*link.arrowColor;
                    if(link.endpoints.sourceTail)links.back()["sourceTail"]=true;
                    if(link.endpoints.targetTail)links.back()["targetTail"]=true;
                }
            }
            if(!n.diagramParent.empty()) {
                jp["notes"].back()["diagramParent"]=n.diagramParent;
                if(n.diagramInterval)jp["notes"].back()["diagramInterval"]=*n.diagramInterval;
                if(!n.diagramRatio.empty())jp["notes"].back()["diagramRatio"]=n.diagramRatio;
            }
            if(n.midiChannel)jp["notes"].back()["midiChannel"]=n.midiChannel;
            if(n.mpeMember)jp["notes"].back()["mpeMember"]=true;
            if(n.sampleOffsetSeconds)jp["notes"].back()["sampleOffsetSeconds"]=n.sampleOffsetSeconds;
            if(n.midiOrder){auto &saved=jp["notes"].back();saved["midiOrder"]=n.midiOrder;saved["midiOrderAt"]=beatJson(n.midiOrderAt);saved["midiCaptureId"]=n.midiCaptureId;}
            if(n.midiOffOrder){auto &saved=jp["notes"].back();saved["midiOffOrder"]=n.midiOffOrder;saved["midiOffOrderAt"]=beatJson(n.midiOffOrderAt);saved["midiCaptureId"]=n.midiCaptureId;}
            if(n.midiKeyRelease){const auto &release=*n.midiKeyRelease;auto &saved=jp["notes"].back();
                saved["midiKeyRelease"]={{"at",beatJson(release.at)},{"startAnchor",beatJson(release.startAnchor)},
                    {"order",release.order},{"velocity",release.velocity},{"zeroVelocityNoteOn",release.zeroVelocityNoteOn}};
                saved["midiCaptureId"]=n.midiCaptureId;
                if(release.logicalEndAnchor)saved["midiKeyRelease"]["logicalEndAnchor"]=beatJson(*release.logicalEndAnchor);
            }
            jp["notes"].back()["pitchCurve"]=json::array();
            for(const auto &point:n.pitchCurve)jp["notes"].back()["pitchCurve"].push_back({{"at",beatJson(point.at)},{"cents",point.cents},{"stepToNext",point.stepToNext}});
            for(auto pair:{std::pair{"pressureCurve",&n.pressureCurve},std::pair{"brightnessCurve",&n.brightnessCurve},std::pair{"volumeCurve",&n.volumeCurve}}){if(pair.second==&n.volumeCurve && pair.second->empty())continue;auto &array=jp["notes"].back()[pair.first];array=json::array();for(const auto &point:*pair.second)array.push_back({{"at",beatJson(point.at)},{"value",point.value},{"stepToNext",point.stepToNext}});}
        }
        j["patterns"].push_back(jp);
    }
    for (auto &c : d.clips)
        j["clips"].push_back({{"id", c.id},
                              {"patternId", c.patternId},
                              {"start", beatJson(c.start)},
                              {"length", beatJson(c.length)},
                              {"row", c.row},
                              {"muted", c.muted},
                              {"channelId", c.channelId},
                              {"sourceOffset", beatJson(c.sourceOffset)},
                              {"loopLength", beatJson(c.loopLength)},
                              {"repeat", c.repeat}, {"audioSource", c.audioSource}});
    for (std::size_t i = 0; i < d.clips.size(); ++i) {
        const auto &clip=d.clips[i];
        auto &saved=j["clips"][i];
        if(clip.channelScoped)saved["channelScoped"]=true;
        if(!clip.sliceGroup.empty())saved["sliceGroup"]=clip.sliceGroup;
        if(clip.repeatPhase.numerator)saved["repeatPhase"]=beatJson(clip.repeatPhase);
    }
    for (const auto &m : d.markers) {
        json saved = {{"id", m.id}, {"type", m.type}, {"label", m.label}, {"at", beatJson(m.at)},
                      {"numerator", m.numerator}, {"denominator", m.denominator}, {"grouping", m.grouping}};
        if (!m.patternId.empty()) saved["patternId"] = m.patternId;
        if (!m.channelId.empty()) saved["channelId"] = m.channelId;
        if (m.type == "scale") {
            saved["scaleId"] = m.scaleId;
            saved["scaleRoot"] = m.scaleRoot;
            saved["scaleRootOffsetCents"] = m.scaleRootOffsetCents;
            if(m.scaleRootOctave!=4)saved["scaleRootOctave"]=m.scaleRootOctave;
            if(m.midiUnisonKey)saved["midiUnisonKey"]=*m.midiUnisonKey;
            saved["scaleFold"] = m.scaleFold;
            if(!m.disabledDegrees.empty())saved["disabledDegrees"]=m.disabledDegrees;
            if(m.scaleSnap)saved["scaleSnap"]=true;
            saved["scaleGrid"] = {{"scale", scaleJson(m.scaleGrid->scale)}, {"edo", m.scaleGrid->edo}};
            if (!m.scaleSpelling.empty()) saved["scaleSpelling"] = m.scaleSpelling;
            if (!m.scaleTemperament.empty()) saved["scaleTemperament"] = m.scaleTemperament;
            saveScaleSettings(saved,m.appearance,m.scaleBuildSource);
            if (m.equalRows)saved["equalRows"]=true;
            if(m.keyboardMode!=MarkerKeyboardMode::Automatic)saved["keyboardMode"]=int(m.keyboardMode);
            if(m.keyboardLayout) {
                saved["keyboardLayout"]=keyboardLayoutData(*m.keyboardLayout);
                saved["keyboardNotation"]=int(m.keyboardNotation);
                if(m.keyboardReferenceEdo)saved["keyboardReferenceEdo"]=m.keyboardReferenceEdo;
            }
        }
        if(m.mapping)saveMarkerMapping(saved,m.mapping.get());
        j["markers"].push_back(std::move(saved));
    }
    return j;
}
std::string documentJson(const Document &d) {
    return projectData(d, false).dump(2);
}
static Document parseProjectDataImpl(json j,const Document *before) {
    const auto &format=j.at("formatVersion");
    if(!format.is_number_integer())throw std::runtime_error("Unsupported project version; original file preserved");
    int version=0;
    if(format.is_number_unsigned()){const auto raw=format.get<std::uint64_t>();if(raw<1 || raw>newestProjectVersion)throw std::runtime_error("Unsupported project version; original file preserved");version=int(raw);}
    else{const auto raw=format.get<std::int64_t>();if(raw<1 || raw>newestProjectVersion)throw std::runtime_error("Unsupported project version; original file preserved");version=int(raw);}
    if(version<27)for(const auto &pattern:j.at("patterns"))for(const auto &note:pattern.at("notes"))if(note.contains("pitchCurve"))for(const auto &point:note.at("pitchCurve"))if(std::abs(point.at("cents").get<double>())>12800)throw std::runtime_error("Extended note pitch curves require project format 27");
    if(version<23) for(const auto &pattern:j.at("patterns")) for(const auto &note:pattern.at("notes")) for(const auto *name:{"pitchCurve","pressureCurve","brightnessCurve"}) if(note.contains(name)) for(const auto &point:note.at(name)) if(point.value("stepToNext",false)) throw std::runtime_error("Step note curves require project format 23");
    if (version < 1 || version > newestProjectVersion)
        throw std::runtime_error("Unsupported project version; original file preserved");
    Document d;
    if(auto settings=j.find("extensionSettings");settings!=j.end()) {
        if(version<extensionSettingsProjectVersion || !settings->is_object() || settings->size()>256)
            throw std::runtime_error("Invalid workspace extension settings.");
        for(const auto &[id,item]:settings->items()) {
            if(id.empty() || id.size()>128 || !item.is_object())throw std::runtime_error("Invalid workspace extension settings.");
            auto data=item.dump();
            if(data.size()>1024*1024)throw std::runtime_error("Extension settings exceed 1 MiB.");
            d.extensionSettings.emplace_back(id,std::move(data));
        }
    }
    if(j.contains("spectralMasks")){
        if(version<39 || !j["spectralMasks"].is_array() || j["spectralMasks"].size()>8)throw std::runtime_error("Spectral masks require project format 39 and at most 8 entries");
        auto number=[](const json &v,const char *key,std::uint64_t maximum){if(!v.at(key).is_number_unsigned())throw std::runtime_error("Invalid spectral mask integer");const auto n=v.at(key).get<std::uint64_t>();if(n>maximum)throw std::runtime_error("Spectral mask integer exceeds limit");return n;};
        for(const auto &v:j["spectralMasks"]){SpectralMaskEdit mask;auto &g=mask.grid;
            mask.id=v.at("id");mask.asset=v.at("asset");mask.fingerprint=v.at("fingerprint");mask.sourceRate=unsigned(number(v,"sourceRate",384000));mask.sourceFrames=number(v,"sourceFrames",maxSpectralSourceFrames);mask.fftSize=unsigned(number(v,"fftSize",65536));mask.startSeconds=v.at("startSeconds");
            g.width=unsigned(number(v,"width",1024));g.height=unsigned(number(v,"height",512));g.durationSeconds=v.at("durationSeconds");g.minimumHz=v.at("minimumHz");g.maximumHz=v.at("maximumHz");
            const auto cells=std::uint64_t(g.width)*g.height;if(g.width<2 || g.height<2 || cells>131072 || !v.at("gainRuns").is_array() || v.at("gainRuns").size()>cells)throw std::runtime_error("Invalid spectral mask grid or runs");g.gain.clear();g.gain.reserve(std::size_t(cells));
            for(const auto &run:v["gainRuns"]){if(!run.is_array() || run.size()!=2 || !run[0].is_number_unsigned() || !run[1].is_number_integer())throw std::runtime_error("Invalid spectral mask run");const auto count=run[0].get<std::uint64_t>();std::int64_t value=0;if(run[1].is_number_unsigned()){const auto raw=run[1].get<std::uint64_t>();if(raw>2400)throw std::runtime_error("Invalid spectral mask run gain");value=std::int64_t(raw);}else value=run[1].get<std::int64_t>();if(!count || count>cells-g.gain.size() || value< -12000 || value>2400)throw std::runtime_error("Spectral mask run exceeds bounds");g.gain.insert(g.gain.end(),std::size_t(count),std::int16_t(value));}
            validateSpectralMaskEdit(mask);d.spectralMasks.push_back(std::move(mask));
        }
    }
    d.bpm = j.at("bpm");
    d.referenceHz = j.at("referenceHz");
    d.masterGain = j.at("masterGain");
    d.edo = j.at("edo");
    if (version >= 4)
        d.tuning = readScale(j.at("tuning"), version >= 12);
    if (version>=scaleSettingsProjectVersion) {
        const PatternPitchGrid grid{d.tuning,d.edo};
        ScaleAppearance appearance;
        readScaleSettings(j.at("tuning"),&grid,appearance,d.scaleBuildSource);
        if (hasScaleAppearance(appearance)) d.appearance.set(std::move(appearance));
    }
    d.loopRange = j.value("loopRange", false);
    if (j.contains("loopStart")) {
        d.loopStart = readBeat(j.at("loopStart"));
        d.loopEnd = readBeat(j.at("loopEnd"));
    }
    auto readShape = [version](const json &point) {
        if (!point.contains("shape")) return AutomationShape::Inherit;
        const auto &shape = point.at("shape");
        if (version < automationShapeProjectVersion || !shape.is_number_integer() ||
            shape < 0 || shape > unsigned(AutomationShape::Wave))
            throw std::runtime_error("Invalid automation shape");
        return static_cast<AutomationShape>(shape.get<unsigned>());
    };
    if (j.contains("tempo"))
        for (auto &v : j["tempo"]) {
            const bool linear=v.value("linearToNext",false);
            if(version<17 && linear)throw std::runtime_error("Linear tempo requires project format 17");
            d.tempo.push_back({v.at("id"), readBeat(v.at("at")), v.at("bpm"),linear,readShape(v)});
        }
    if(j.contains("automationClipOrder")) {
        const auto &order = j.at("automationClipOrder");
        if(version < automationPlaylistProjectVersion || !order.is_array() || order.size() > 578 + 33 * builtinEffectCount)
            throw std::runtime_error("Invalid automation list order");
        d.automationClipOrder = order.get<std::vector<std::string>>();
    }
    const auto readDetached = [version](const json &entry, const char *key) {
        if(!entry.contains(key))return false;
        if(version < detachedAutomationProjectVersion)throw std::runtime_error("Detached automation requires project format 66");
        return entry.at(key).get<bool>();
    };
    d.tempoOutsideArrangement = readDetached(j, "tempoOutsideArrangement");
    if(j.contains("tempoAutomationEnabled")) {
        if(version < automationPlaylistProjectVersion)throw std::runtime_error("Tempo automation bypass requires project format 65");
        d.tempoAutomationEnabled=j.at("tempoAutomationEnabled").get<bool>();
    }
    d.tempoAutomationName=j.value("tempoAutomationName",std::string{});
    if(auto it=j.find("tonnetz");it!=j.end()){
        if(version<tonnetzProjectVersion || !it->is_object())throw std::runtime_error("Invalid Tonnetz settings");
        const auto integer=[&](const char *name){
            const auto &value=it->at(name);
            if(!value.is_number_integer() || value.get<double>() < -1 || value.get<double>()>maxTuningDegrees)
                throw std::runtime_error("Invalid Tonnetz setting");
            return value.get<int>();
        };
        d.tonnetz={it->at("enabled").get<bool>(),integer("edo"),integer("note"),integer("octave"),
                   integer("notation"),it->at("offset").get<std::string>(),it->at("tolerance").get<double>()};
        d.tonnetz.showAxes=it->value("showAxes",true);
        d.tonnetz.showStats=it->value("showStats",true);
        if(it->contains("valMode")) {
            const auto mode=it->at("valMode").get<std::string>();
            if(mode=="marker")d.tonnetz.valMode=TonnetzValMode::Marker;
            else if(mode=="patent")d.tonnetz.valMode=TonnetzValMode::Patent;
            else if(mode=="wart")d.tonnetz.valMode=TonnetzValMode::Wart;
            else if(mode=="custom")d.tonnetz.valMode=TonnetzValMode::Custom;
            else throw std::runtime_error("Invalid Tonnetz Val mode");
        }
        if(it->contains("valBasis") || it->contains("basisWarts")) {
            if(version<subgroupVersion)throw std::runtime_error("Invalid Tonnetz subgroup version");
            d.tonnetz.valBasis=it->at("valBasis").get<std::string>();
            d.tonnetz.basisWarts=it->value("basisWarts",std::vector<int>{});
        }
        d.tonnetz.valText=it->value("valText",std::string{});
    }
    readIntervalMappings(j,d,version);
    if (j.contains("chordAnnotations")) {
        const auto &saved = j.at("chordAnnotations");
        if (version < chordAnnotationProjectVersion || !saved.is_object() || saved.size() > 65536)
            throw std::runtime_error("Invalid chord annotations");
        for (const auto &[key, entry] : saved.items()) {
            if (!entry.at("rootVoice").is_number_unsigned()) throw std::runtime_error("Invalid chord root");
            ChordAnnotation value{entry.at("identity").get<std::string>(),entry.at("label").get<std::string>(),
                entry.at("rootVoice").get<std::uint64_t>()};
            if (entry.contains("native")) {
                const auto &shape = entry.at("native");
                const auto &voices = shape.at("voices");
                if (!voices.is_array() || voices.empty() || voices.size() > 2048) throw std::runtime_error("Invalid native chord");
                auto &native = value.native.emplace();
                native.root = shape.at("root").get<std::string>();
                native.rootCents = shape.at("rootCents");
                native.globalCents = shape.at("globalCents");
                native.continuous = shape.at("continuous");
                for (const auto &v : voices) {
                    if (!v.is_array() || v.size()!=2 || !v[0].is_number_integer()) throw std::runtime_error("Invalid chord degree");
                    native.voices.push_back({v[0].get<std::int64_t>(),v[1].get<double>()});
                }
            }
            if (value.identity.empty()) {
                const auto parsed=parseNativeChord(value.label);
                if (!value.native) value.native=parsed;
                if (parsed && parsed==value.native) {
                    auto canonical=formatNativeChord(*parsed,true);
                    if (canonical.size()<=4096) value.label=std::move(canonical);
                }
            }
            d.chordAnnotations.emplace_back(key,std::move(value));
        }
    }
    const auto readColor = [version](const json &rgb) {
        if(version < arrangementTrackProjectVersion || !rgb.is_number_integer() || rgb < 0 || rgb > 0xffffffu)
            throw std::runtime_error("Invalid arrangement color");
        return rgb.get<std::uint32_t>();
    };
    const auto readAutomationColor = [&](const json &rgb) {
        if(version < automationToolsProjectVersion)throw std::runtime_error("Automation colors require project format 64");
        return readColor(rgb);
    };
    if(j.contains("tempoAutomationColor"))d.tempoAutomationColor=readAutomationColor(j.at("tempoAutomationColor"));
    const auto readArrangementRow = [version](const json &row) {
        if(version < arrangementTrackProjectVersion || !row.is_number_integer() || row < 0 || row > Clip::maxRow)
            throw std::runtime_error("Invalid arrangement track row");
        return row.get<int>();
    };
    if(j.contains("arrangementTracks")) {
        const auto &tracks=j.at("arrangementTracks");
        if(version < arrangementTrackProjectVersion || !tracks.is_array() || tracks.size() > Clip::maxRow + 1)
            throw std::runtime_error("Invalid arrangement tracks");
        for(const auto &entry : tracks) {
            const auto row=readArrangementRow(entry.at("row"));
            ArrangementTrack track;
            track.name=entry.value("name",std::string{});
            track.automaticColor=entry.value("automaticColor",false);
            if(entry.contains("rgb"))track.color=readColor(entry.at("rgb"));
            if(entry.contains("icon")) {
                const auto &icon=entry.at("icon");
                if(!icon.is_number_integer() || icon < 0 || icon > unsigned(ArrangementTrackIcon::Mic))
                    throw std::runtime_error("Invalid arrangement track icon");
                track.icon=ArrangementTrackIcon(icon.get<unsigned>());
            }
            track.muted=entry.value("muted",false);
            track.hideReferenceNotes=entry.value("hideReferenceNotes",false);
            const auto pos=arrangementTrackPosition(d,row);
            if(pos!=d.arrangementTracks.end() && pos->row==row)
                throw std::runtime_error("Duplicate arrangement track row");
            d.arrangementTracks.insert(pos,{row,std::move(track)});
        }
    }
    if(j.contains("arrangementSoloRow"))d.arrangementSoloRows.push_back(readArrangementRow(j.at("arrangementSoloRow")));
    if(j.contains("arrangementSoloRows")) {
        const auto &rows=j.at("arrangementSoloRows");
        if(!d.arrangementSoloRows.empty() || !rows.is_array() || rows.size()>Clip::maxRow+1)
            throw std::runtime_error("Invalid solo arrangement tracks");
        for(const auto &row:rows)d.arrangementSoloRows.push_back(readArrangementRow(row));
        std::ranges::sort(d.arrangementSoloRows);
    }
    if(j.contains("tempoAutomationRow")) {
        const auto &row=j.at("tempoAutomationRow");
        if(version<placedAutomationProjectVersion || !row.is_number_integer() || row<0 || row>Clip::maxRow)
            throw std::runtime_error("Invalid tempo automation row");
        d.tempoAutomationRow=row.get<int>();
    }
    if(version<linkedAutomationProjectVersion && !d.tempoAutomationName.empty())
        throw std::runtime_error("Named automation requires project format 60");
    if (j.contains("automation"))
        for (auto &v : j["automation"]) {
            AutomationLane lane{v.at("id"), v.at("channelId"), v.at("parameter"), v.at("enabled"),
                                v.at("step")};
            lane.anchorPatternId=v.value("anchorPatternId",std::string{});
            lane.anchorClipId=v.value("anchorClipId",std::string{});
            lane.outsideArrangement=readDetached(v, "outsideArrangement");
            lane.name=v.value("name",std::string{});
            if(v.contains("clipColor"))lane.clipColor=readAutomationColor(v.at("clipColor"));
            if(v.contains("arrangementRow")) {
                const auto &row=v.at("arrangementRow");
                if(version<placedAutomationProjectVersion || !row.is_number_integer() || row<0 || row>Clip::maxRow)
                    throw std::runtime_error("Invalid automation row");
                lane.arrangementRow=row.get<int>();
            }
            if(version<linkedAutomationProjectVersion && (!lane.anchorPatternId.empty() || !lane.anchorClipId.empty() || !lane.name.empty()))
                throw std::runtime_error("Linked automation requires project format 60");
            if(const auto target = builtinEffectTarget(lane.parameter)) {
                if(version < builtinEffectAutomationProjectVersion)
                    throw std::runtime_error("Built-in effect automation requires project format 61");
                if(version < automationToolsProjectVersion && target->parameter >= BuiltinEffectParameter::CompressorEnabled)
                    throw std::runtime_error("Compressor and delay automation requires project format 64");
            }
            if(version<pedalAutomationProjectVersion && pedalAutomationTarget(lane.parameter))
                throw std::runtime_error("Pedal automation requires project format 88");
            if(version<16 && eqAutomationTarget(lane.parameter))throw std::runtime_error("EQ automation requires project format 16");
            if(version<14 && pluginAutomationId(lane.parameter))throw std::runtime_error("Plugin automation requires project format 14");
            if (version < 13 && lane.channelId.empty())
                throw std::runtime_error("Master automation requires project format 13");
            for (auto &point : v.at("points")) {
                lane.points.push_back(
                    {point.at("id"), readBeat(point.at("at")), point.at("value"), readShape(point)});
                if(point.contains("shapeSection")){
                    const auto &s=point.at("shapeSection");
                    if(version<automationSectionProjectVersion || !s.is_array() || s.size()!=4)
                        throw std::runtime_error("Invalid automation section");
                    lane.points.back().section=std::make_shared<const AutomationSection>(
                        AutomationSection{s.at(0),s.at(1),s.at(2),s.at(3)});
                }
            }
            d.automation.push_back(std::move(lane));
        }
    d.timeSnap = j.at("timeSnap");
    d.pitchSnap = j.at("pitchSnap");
    const auto readSnapFlag = [version](const json &item, const char *key) {
        if(!item.contains(key))return false;
        if(version < markerSnapProjectVersion)throw std::runtime_error("Marker pitch snap requires project format 68.");
        return item.at(key).get<bool>();
    };
    d.explicitPitchSnapTuning = readSnapFlag(j, "explicitPitchSnapTuning");
    if(j.contains("rackGroups")) {
        const auto &groups = j.at("rackGroups");
        if(version < rackGroupsProjectVersion || !groups.is_array() || groups.size() > 256)
            throw std::runtime_error("Invalid channel filter groups.");
        d.rackGroups = groups.get<std::vector<std::string>>();
    }
    d.channels.clear();
    d.patterns.clear();
    d.clips.clear();
    for (auto &x : j.at("channels")) {
        d.channels.push_back({x.at("id"), x.at("name"), x.at("kind"), x.at("asset"), x.at("bank"),
                              x.at("preset"), x.at("mixer"), x.at("gain"), x.at("pan"),
                              x.at("muted")});
        if(version < rackGroupsProjectVersion && x.contains("rackGroup"))
            throw std::runtime_error("Channel groups require project format 67.");
        d.channels.back().rackGroup = x.value("rackGroup", std::string{});
        if (const auto saved = x.find("keyLabels"); saved != x.end()) {
            if (version < instrumentKeyLabelsProjectVersion)
                throw std::runtime_error("Invalid instrument key labels.");
            d.channels.back().keyLabels = parseKeyLabels(*saved,version>=hiddenKeyPitchNameProjectVersion,Channel::firstRollKey,Channel::lastRollKey);
        }
        if(const auto saved=x.find("tunedKeyLabels");saved!=x.end()) {
            if(version<tunedKeyLabelsProjectVersion)throw std::runtime_error("Invalid instrument key labels.");
            d.channels.back().tunedKeyLabels=parseKeyLabels(*saved,true,-maxTunedKeyLabelPitch,maxTunedKeyLabelPitch);
        }
        d.channels.back().pluginState = x.value("pluginState", std::string{});
        d.channels.back().autoPluginPitch = isPluginKind(d.channels.back().kind) && x.value("autoPluginPitch",false);
        if(hasHostPitch(d.channels.back().pluginState)){
            if(version<hostPitchProjectVersion || !isPluginKind(d.channels.back().kind))
                throw std::runtime_error("Host pitch requires a plugin channel and project format 97");
            (void)pluginHostPitch(d.channels.back().pluginState);
        }
        if(x.contains("sf2Tone")) {
            const auto &tone=x.at("sf2Tone");
            auto &values=d.channels.back().sf2Tone.values;
            if(version<sf2ToneProjectVersion || !tone.is_array() || tone.size()!=values.size() ||
               !std::ranges::all_of(tone,[](const auto &value){return value.is_number();}))
                throw std::runtime_error("Invalid SoundFont tone parameters");
            tone.get_to(values);
        }
        if(x.contains("arrangementColor")) {
            const auto &color=x.at("arrangementColor");
            if(version<markerProjectVersion || !color.is_number_integer() || color<0 || color>Channel::arrangementColorCount)
                throw std::runtime_error("Invalid track color");
            d.channels.back().arrangementColor=color.get<unsigned>();
        }
        if(version<40 && d.channels.back().kind=="additive")throw std::runtime_error("Additive instrument requires project format 40");
        if(version<drumKitProjectVersion && d.channels.back().kind=="drumpad")
            throw std::runtime_error("Drum Pads requires project format 98");
        if(d.channels.back().kind=="raster"){
            const auto &state=d.channels.back().pluginState;
            const auto settings=readRasterSettings(state);
            if (version < expandedRasterProjectVersion && usesExpandedRasterParameters(settings))
                throw std::runtime_error("Expanded RasterTone parameters require project format 74");
            if(version<rasterExtendedVolumeProjectVersion && settings.volume>RasterSettings::nativeMaxVolume)
                throw std::runtime_error("Extended RasterTone volume requires project format 71");
            if(version<32 && settings.intervalDivisions!=12)throw std::runtime_error("RasterTone interval tuning requires project format 32");
            if(version<31 && (settings.sequence || settings.namedPreset>=0))
                throw std::runtime_error("RasterTone presets and sequences require project format 31");
            if(version<30 && settings.customTones)throw std::runtime_error("RasterTone custom tables require project format 30");
            if(version<29 && !state.empty())throw std::runtime_error("RasterTone parameters require project format 29");
        }
        if(x.contains("recordedTakes")){
            if(version<34)throw std::runtime_error("Recorded audio takes require project format 34");
            const auto &saved=x.at("recordedTakes");
            for(const auto *field:{"rate","selected","sourceFrames"})if(!saved.at(field).is_number_unsigned())throw std::runtime_error("Invalid recorded audio take integer");
            if(saved.at("rate").get<std::uint64_t>()>384000 || saved.at("selected").get<std::uint64_t>()>=512 ||
               !saved.at("regions").is_array() || saved.at("regions").size()>512)throw std::runtime_error("Invalid recorded audio takes");
            RecordedAudioTakes g{saved.at("id"),saved.at("patternId"),saved.at("noteId"),saved.at("rate"),saved.at("selected"),saved.at("sourceFrames"),readBeat(saved.at("at")),readBeat(saved.at("length"))};
            for(const auto &r:saved.at("regions")){
                for(const auto *field:{"firstFrame","frames","pass"})if(!r.at(field).is_number_unsigned())throw std::runtime_error("Invalid recorded audio region integer");
                g.regions.push_back({r.at("id"),r.at("firstFrame"),r.at("frames"),r.at("pass"),readBeat(r.at("offset")),readBeat(r.at("length"))});
            }
            validateRecordedAudioTakes(g);d.channels.back().recordedTakes=std::move(g);
        }
        d.channels.back().pluginOutputRoutes=x.value("pluginOutputRoutes",std::vector<int>{});
        d.channels.back().pluginOutputIds=x.value("pluginOutputIds",std::vector<std::uint32_t>{});
        if(x.contains("vst3OutputIdentities")){
            const auto &ports=x.at("vst3OutputIdentities");
            if(version<48 || !ports.is_array() || ports.empty() || ports.size()>32)
                throw std::runtime_error("Invalid format 48 VST3 output identities");
            for(const auto &port:ports){
                const auto &width=port.at("channels");
                if(!width.is_number_unsigned() || width.get<std::uint64_t>()>64)
                    throw std::runtime_error("Invalid VST3 output channel count");
                d.channels.back().vst3OutputIdentities.push_back({port.at("name").get<std::string>(),
                    width.get<std::uint32_t>(),port.at("main").get<bool>()});
            }
        }
        if(version<19 && !d.channels.back().pluginOutputIds.empty())throw std::runtime_error("Stable output routes require format 19");
        if(version<20 && d.channels.back().pluginOutputRoutes.size()>8)throw std::runtime_error("Expanded output routes require format 20");
        if(version<18 && !d.channels.back().pluginOutputRoutes.empty())throw std::runtime_error("Plugin output routes require format 18");
        if (version >= 2) {
            auto &c = d.channels.back();
            c.solo = x.at("solo");
            auto &v = x.at("sampler");
            c.sampler = {v.at("rootHz"),    v.at("startSeconds"), v.at("endSeconds"),
                         v.at("fineCents"), v.at("attack"),       v.at("decay"),
                         v.at("sustain"),   v.at("release"),      v.at("loop"),
                         v.at("reverse")};
            c.sampler.resamplingQuality=v.value("resamplingQuality",0);
            c.sampler.tempoSync=v.value("tempoSync",false);c.sampler.sourceBpm=v.value("sourceBpm",120.);
            c.sampler.playbackRate=v.value("playbackRate",1.);
            if(v.contains("processing")){
                const auto &processing=v.at("processing");
                if(version<audioClipSettingsProjectVersion || !processing.is_object())
                    throw std::runtime_error("Invalid sample processing settings");
                c.sampler.processing={processing.value("removeDc",false),processing.value("normalize",false),
                    processing.value("invertPolarity",false),processing.value("swapStereo",false)};
            }
            if(version<samplerPlaybackRateProjectVersion && c.sampler.playbackRate!=1.)
                throw std::runtime_error("Sample playback speed requires project format 59");
            if(v.contains("tempoVoices")){const auto &count=v.at("tempoVoices");if(!count.is_number_integer() || (count.is_number_unsigned()?count.get<std::uint64_t>()>32:(count.get<std::int64_t>()<1 || count.get<std::int64_t>()>32)))throw std::runtime_error("Invalid tempo voice count");c.sampler.tempoVoices=count.get<unsigned>();}
            if(version<41 && (c.sampler.tempoSync || c.sampler.sourceBpm!=120 || c.sampler.tempoVoices!=8))throw std::runtime_error("Tempo sample playback requires project format 41");
            if(version<24 && c.sampler.resamplingQuality!=0)throw std::runtime_error("Sinc resampling requires project format 24");
        }
    }
    std::size_t remainingSysEx=maxProjectSysExBytes;
    for (auto &x : j.at("patterns")) {
        AdaptiveRecipes recipes;
        if(const auto saved=x.find("adaptiveSettings");saved!=x.end()) {
            if(version<adaptiveProjectVersion || !saved->is_array() || saved->size()>x.at("notes").size())
                throw std::runtime_error("Invalid adaptive tuning settings");
            for(const auto &entry:*saved) {
                auto recipe=std::make_shared<const std::string>(entry.dump());
                readLinkRecipe(*recipe);
                recipes.push_back(std::move(recipe));
            }
        }
        Pattern p;
        p.id = x.at("id");
        p.name = x.at("name");
        if(x.contains("clipColor"))p.clipColor=readColor(x.at("clipColor"));
        if (x.contains("arrangementOnly")) {
            if (version < sharedPatternsProjectVersion || !x.at("arrangementOnly").is_boolean())
                throw std::runtime_error("Invalid arrangement-only pattern");
            p.arrangementOnly = x.at("arrangementOnly").get<bool>();
        }
        if(x.contains("audioClip")) {
            const auto &audio=x.at("audioClip");
            if(version<audioClipSettingsProjectVersion || !audio.is_object() ||
               !audio.at("icon").is_number_integer() || audio.at("icon")<0 || audio.at("icon")>AudioClipSettings::maxIcon)
                throw std::runtime_error("Invalid audio clip settings");
            if(audio.contains("channelId") && version<audioClipChannelProjectVersion)
                throw std::runtime_error("Audio clip channel requires project format 70");
            p.audioClip=AudioClipSettings{audio.value("group",std::string{}),audio.at("icon").get<int>(),
                audio.value("cutSelf",false),audio.value("channelId",std::string{})};
        }
        if(const auto edo=x.find("keyboardEdo");edo!=x.end()) {
            if(version<keyboardFallbackProjectVersion || !edo->is_number_integer() || *edo<1 || *edo>maxTuningDegrees)
                throw std::runtime_error("Invalid keyboard fallback tuning");
            p.keyboardFallback=PatternPitchGrid{TuningScale{},edo->get<int>()};
        }
        if(const auto origin=x.find("keyboardOrigin");origin!=x.end()) {
            if(version<keyboardOriginProjectVersion || !p.keyboardFallback)
                throw std::runtime_error("Invalid keyboard fallback tuning");
            p.setKeyboardFallback(p.keyboardFallback->edo,parseKeyboardOrigin(*origin));
        }
        if (const auto tuning=x.find("midiTuning"); tuning!=x.end()) {
            if (version<midiTuningProjectVersion) throw std::runtime_error("MIDI tuning estimate requires project format 81");
            p.midiTuning.emplace();
            if (!tuning->is_null()) p.midiTuning->grid=readPitchGrid(*tuning,false);
        }
        if (x.contains("pitchGrid")) {
            if (version < 50)
                throw std::runtime_error("Pattern pitch grids require project format 50");
            p.pitchGrid = readPitchGrid(x.at("pitchGrid"), true);
            if (version>=scaleSettingsProjectVersion) {
                ScaleAppearance appearance;
                readScaleSettings(x.at("pitchGrid"),&*p.pitchGrid,appearance,p.scaleBuildSource);
                if (hasScaleAppearance(appearance)) p.appearance.set(std::move(appearance));
            }
            p.pitchGrid->allowMarkerSnap = readSnapFlag(x.at("pitchGrid"), "allowMarkerSnap");
        }
        if(x.contains("pluginInputStates")){
            const auto &states=x.at("pluginInputStates");
            if(!states.is_array() || states.size()>32)throw std::runtime_error("Invalid plugin input initial state array");
            if(version<38 && !states.empty())throw std::runtime_error("Plugin input initial state requires project format 38");
            for(const auto &s:states){
                auto uintField=[](const json &v,std::uint64_t max){
                    if(!v.is_number_integer() || v<0 || v>max)throw std::runtime_error("Invalid plugin input initial integer");
                    return v.get<std::uint32_t>();
                };
                Pattern::PluginInputState state{s.at("channelId"),s.at("sourceKind"),s.at("sourceAsset"),int(uintField(s.at("sourceIndex"),INT_MAX)),s.at("origin")};
                const auto &controls=s.at("controls");
                if(!controls.is_array() || controls.size()>4096)throw std::runtime_error("Invalid plugin input initial controls");
                for(const auto &c:controls){
                    using Kind=Pattern::PluginInputControl::Kind;const auto kind=c.at("kind").get<std::string>();
                    if(kind!="controller" && kind!="program" && kind!="parameter")throw std::runtime_error("Unknown plugin input initial control kind");
                    if(!c.at("value").is_number())throw std::runtime_error("Invalid plugin input initial value");
                    state.controls.push_back({kind=="controller"?Kind::Controller:kind=="program"?Kind::Program:Kind::Parameter,
                        uintField(c.at("channel"),15),uintField(c.at("number"),UINT32_MAX),c.at("value").get<double>()});
                }
                p.pluginInputStates.push_back(std::move(state));
            }
        }
        p.midiCaptureId=x.value("midiCaptureId",std::string{});if(version<33 && !p.midiCaptureId.empty())throw std::runtime_error("MIDI capture order requires project format 33");
        if(x.contains("midiSysEx")){
            const auto &events=x.at("midiSysEx");
            if(!events.is_array() || events.size()>maxPatternSysExEvents)throw std::runtime_error("Invalid SysEx event array");
            if(version<37 && !events.empty())throw std::runtime_error("SysEx events require project format 37");
            for(const auto &saved:events){
                if(!saved.at("bytes").is_string())throw std::runtime_error("Invalid SysEx bytes field");
                Pattern::SysExEvent e{saved.at("id"),readBeat(saved.at("at")),saved.at("channelId"),decodeSysEx(saved.at("bytes").get_ref<const std::string&>(),remainingSysEx)};
                if(saved.contains("order")){if(!saved.at("order").is_number_unsigned() && !saved.at("order").is_number_integer())throw std::runtime_error("Invalid SysEx order");if(saved.at("order")<0 || saved.at("order")>1000000)throw std::runtime_error("Invalid SysEx order");e.order=saved.at("order");if(e.order || saved.contains("orderAt"))e.orderAt=readBeat(saved.at("orderAt"));}
                p.midiSysEx.push_back(std::move(e));
            }
        }
        if(x.contains("masterExpression")){
            if(version<47)throw std::runtime_error("Master expression events require project format 47");
            const auto &events=x.at("masterExpression");
            if(!events.is_array() || events.size()>65536)throw std::runtime_error("Invalid master expression array");
            for(const auto &e:events){
                const auto &channel=e.at("midiChannel");const auto &value=e.at("value");const auto &brightness=e.at("brightness");
                if(!channel.is_number_integer() || channel<0 || channel>15 || !value.is_number() || !brightness.is_boolean())throw std::runtime_error("Invalid master expression fields");
                p.masterExpression.push_back({e.at("id"),readBeat(e.at("at")),e.at("channelId"),channel.get<unsigned>(),value.get<double>(),brightness.get<bool>()});
            }
        }
        if(x.contains("masterPitch")){
            if(version<46)throw std::runtime_error("Master pitch events require project format 46");
            const auto &events=x.at("masterPitch");
            if(!events.is_array() || events.size()>65536)throw std::runtime_error("Invalid master pitch array");
            for(const auto &e:events){
                const auto &channel=e.at("midiChannel");const auto &cents=e.at("cents");
                if(!channel.is_number_integer() || channel<0 || channel>15 || !cents.is_number())throw std::runtime_error("Invalid master pitch fields");
                p.masterPitch.push_back({e.at("id"),readBeat(e.at("at")),e.at("channelId"),channel.get<unsigned>(),cents.get<double>()});
            }
        }
        if(x.contains("midiControls")){
            const auto &controls=x.at("midiControls");
            if(!controls.is_array() || controls.size()>65536)throw std::runtime_error("Invalid MIDI controller array");
            if(version<28 && !controls.empty())throw std::runtime_error("MIDI controller events require project format 28");
            for(const auto &c:controls){const auto kind=c.value("kind",std::string("controller"));if(kind!="controller" && kind!="programChange")throw std::runtime_error("Unknown MIDI channel event kind");
                if(kind=="programChange" && version<33)throw std::runtime_error("Program Change events require project format 33");
                p.midiControls.push_back({c.at("id"),readBeat(c.at("at")),c.at("channelId"),c.at("midiChannel"),c.at("controller"),c.at("value"),c.at("consumed"),kind=="programChange"?MidiControlKind::ProgramChange:MidiControlKind::Controller});
                if(c.contains("order")){if(!c["order"].is_number_integer())throw std::runtime_error("Invalid MIDI event order");auto &event=p.midiControls.back();event.order=c.at("order");if(event.order){if(version<33)throw std::runtime_error("MIDI capture order requires project format 33");event.orderAt=readBeat(c.at("orderAt"));}}}
        }
        for (auto &y : x.at("notes")) {
            const auto pitch=readPitch(y.at("pitch"));
            p.notes.push_back({y.at("id"), readBeat(y.at("start")), readBeat(y.at("duration")),
                               pitch, y.at("velocity"), y.at("channelId"),
                               y.value("glideCents", 0.), y.value("glideBeats", 1.)});
            if(y.contains("adaptiveJI")) {
                if(version<adaptiveProjectVersion)throw std::runtime_error("Adaptive JI requires project format 94");
                if(version<adaptiveBaseVersion && y.at("adaptiveJI").contains("originalPitch"))
                    throw std::runtime_error("Restorable base pitch requires project format 95");
                p.notes.back().adaptive=readAdaptive(y.at("adaptiveJI"),recipes);
            }
            if(y.contains("pitchLinks") || y.contains("pitchLinkAnchor")) {
                if(version<pitchLinkProjectVersion)throw std::runtime_error("Pitch links require project format 91");
                auto &note=p.notes.back();
                note.pitchLinkAnchor=y.value("pitchLinkAnchor",false);
                if(const auto links=y.find("pitchLinks");links!=y.end()) {
                    if(!links->is_array() || links->size()>100000)throw std::runtime_error("Invalid pitch links");
                    for(const auto &entry:*links) {
                        const auto &factors=entry.at("factors");
                        const auto cents=entry.at("cents").get<double>();
                        if(!factors.is_array() || factors.size()>100000 || !std::isfinite(cents) || cents<0. ||
                           entry.at("target").get<std::string>()!=note.id)
                            throw std::runtime_error("Invalid pitch link interval");
                        PitchLink link{entry.at("source").get<std::string>(),{}};
                        if(auto color=entry.find("arrowColor");color!=entry.end()){
                            if(!color->is_number_unsigned() || *color>0xffffffu)throw std::runtime_error("Invalid pitch link color");
                            link.arrowColor=color->get<std::uint32_t>();
                        }
                        if(entry.contains("sourceTail") || entry.contains("targetTail")) {
                            if(version<pitchLinkEndpointsProjectVersion)
                                throw std::runtime_error("Pitch link endpoints require project format 92");
                            link.endpoints={entry.value("sourceTail",false),entry.value("targetTail",false)};
                        }
                        const bool down=entry.at("down").get<bool>();
                        link.interval.cents=down && cents!=0.?-cents:cents;
                        link.interval.downAtUnison=factors.empty() && cents==0. && down;
                        for(const auto &factor:factors) {
                            if(!factor.at("n").is_number_unsigned() || !factor.at("d").is_number_unsigned())
                                throw std::runtime_error("Invalid pitch link ratio");
                            auto numerator=factor.at("n").get<std::uint64_t>();
                            auto denominator=factor.at("d").get<std::uint64_t>();
                            if(!denominator || numerator<denominator || std::gcd(numerator,denominator)!=1)
                                throw std::runtime_error("Invalid pitch link ratio");
                            if(factor.at("down").get<bool>()) {
                                if(numerator==denominator && cents==0. && factors.size()==1)link.interval.downAtUnison=true;
                                std::swap(numerator,denominator);
                            }
                            link.interval.factors.push_back({numerator,denominator});
                        }
                        readNominalLink(entry,link,version);
                        note.pitchLinks.push_back(std::move(link));
                    }
                }
            }
            if((y.contains("noteColor") || y.contains("muted")) && version < noteStyleProjectVersion)
                throw std::runtime_error("Note colors and mute require project format 51");
            if(y.contains("pan")) {
                if(version < notePanProjectVersion || !y.at("pan").is_number())
                    throw std::runtime_error("Invalid note pan");
                p.notes.back().pan = y.at("pan").get<double>();
            }
            if(y.contains("noteColor")) {
                const auto &color=y.at("noteColor");
                if(!color.is_number_integer() || color.get<std::uint64_t>() > Note::colorCount)
                    throw std::runtime_error("Invalid note color");
                p.notes.back().noteColor=color.get<unsigned>();
            }
            if(y.contains("muted")) {
                const auto &muted=y.at("muted");
                if(!muted.is_boolean())throw std::runtime_error("Invalid note mute state");
                p.notes.back().muted=muted.get<bool>();
            }
            p.notes.back().diagramParent=y.value("diagramParent",std::string{});
            if(y.contains("diagramRatio")) {
                if(version<linkedNoteRatioProjectVersion)throw std::runtime_error("Linked note ratio requires project format 89");
                p.notes.back().diagramRatio=y.at("diagramRatio").get<std::string>();
            }
            if(p.notes.back().diagramParent.size()>256)
                throw std::runtime_error("Invalid chord diagram parent");
            if(const auto interval=y.find("diagramInterval");interval!=y.end()) {
                if(p.notes.back().diagramParent.empty() || !interval->is_number_integer() ||
                   *interval < -7 || *interval > 7)throw std::runtime_error("Invalid chord diagram interval");
                p.notes.back().diagramInterval=interval->get<int>();
            }
            p.notes.back().midiChannel=y.value("midiChannel",0u);
            if(y.contains("mpeMember")){
                const auto &member=y.at("mpeMember");
                if(version<49 || !member.is_boolean())throw std::runtime_error("MPE member notes require project format 49");
                p.notes.back().mpeMember=member.get<bool>();
            }
            if(y.contains("sampleOffsetSeconds")){if(version<35)throw std::runtime_error("Note sample offsets require project format 35");p.notes.back().sampleOffsetSeconds=y.at("sampleOffsetSeconds");}
            if(y.contains("midiOrder")){if(!y["midiOrder"].is_number_integer())throw std::runtime_error("Invalid MIDI note order");auto &note=p.notes.back();note.midiOrder=y.at("midiOrder");if(note.midiOrder){if(version<33)throw std::runtime_error("MIDI capture order requires project format 33");note.midiOrderAt=readBeat(y.at("midiOrderAt"));note.midiCaptureId=y.at("midiCaptureId");}}
            if(y.contains("midiOffOrder") || y.contains("midiOffOrderAt")){
                if(version<42 || !y.at("midiOffOrder").is_number_integer())throw std::runtime_error("MIDI release order requires project format 42");
                auto &note=p.notes.back();note.midiOffOrder=y.at("midiOffOrder");note.midiOffOrderAt=readBeat(y.at("midiOffOrderAt"));note.midiCaptureId=y.at("midiCaptureId");
                if(note.midiOffOrder && !note.midiOrder && version<43)throw std::runtime_error("Independent MIDI release order requires project format 43");
            }
            if(y.contains("midiKeyRelease")){
                if(version<44)throw std::runtime_error("Physical MIDI releases require project format 44");
                const auto &release=y.at("midiKeyRelease");
                if(!release.at("order").is_number_integer() || !release.at("velocity").is_number_integer() || !release.at("zeroVelocityNoteOn").is_boolean())
                    throw std::runtime_error("Invalid MIDI physical release");
                const auto order=release.at("order").get<std::int64_t>(),velocity=release.at("velocity").get<std::int64_t>();
                if(order<1 || order>1000000 || velocity<0 || velocity>127)throw std::runtime_error("Invalid MIDI physical release");
                auto &note=p.notes.back();note.midiKeyRelease=NoteKeyRelease{readBeat(release.at("at")),readBeat(release.at("startAnchor")),std::uint64_t(order),unsigned(velocity),release.at("zeroVelocityNoteOn").get<bool>()};
                if(release.contains("logicalEndAnchor")){
                    if(version<45)throw std::runtime_error("Physical MIDI end anchors require project format 45");
                    note.midiKeyRelease->logicalEndAnchor=readBeat(release.at("logicalEndAnchor"));
                }
                note.midiCaptureId=y.at("midiCaptureId");
            }

            if(version<28 && p.notes.back().midiChannel)throw std::runtime_error("MIDI source channels require project format 28");
            for(auto pair:{std::pair{"pressureCurve",&p.notes.back().pressureCurve},std::pair{"brightnessCurve",&p.notes.back().brightnessCurve},std::pair{"volumeCurve",&p.notes.back().volumeCurve}})if(y.contains(pair.first)){
                if(pair.second==&p.notes.back().volumeCurve && version<noteVolumeProjectVersion)throw std::runtime_error("Note volume curves require project format 54");
                const auto &array=y.at(pair.first);if(!array.is_array() || array.size()>4096)throw std::runtime_error("Invalid expression curve array");
                if(version<22 && !array.empty())throw std::runtime_error("Normalized expression curves require project format 22");
                for(const auto &point:array)pair.second->push_back({readBeat(point.at("at")),point.at("value"),point.value("stepToNext",false)});
            }
            if(y.contains("pitchCurve")){
                if(version<21 && !y["pitchCurve"].empty())throw std::runtime_error("Pitch curves require project format 21");
                if(!y["pitchCurve"].is_array() || y["pitchCurve"].size()>4096)throw std::runtime_error("Invalid pitch curve array");
                for(const auto &point:y["pitchCurve"])p.notes.back().pitchCurve.push_back({readBeat(point.at("at")),point.at("cents"),point.value("stepToNext",false)});
            }
            if (const auto slide = y.find("slide"); slide != y.end()) {
                const auto &shape = slide->at("shape");
                if (version < noteSlideProjectVersion || !shape.is_number_integer() ||
                    shape < 1 || shape > unsigned(AutomationShape::Wave))
                    throw std::runtime_error("Invalid note slide");
                p.notes.back().slide = NoteSlide{slide->at("target").get<std::string>(), AutomationShape(shape.get<unsigned>())};
            }
        }
        readFjs(x,p,version);
        if(before && !hasNominalLinks(p)) {
            const auto prior=std::ranges::find(before->patterns,p.id,&Pattern::id);
            if(prior!=before->patterns.end()) {
                reconcilePitchLinks(p,*prior,d.referenceHz);
                reconcileAdaptive(p,*prior,d.referenceHz);
            }
        }
        if(!hasNominalLinks(p)) {
            validatePitchLinks(p,d.referenceHz);
            validateAdaptive(p,d.referenceHz);
        }
        d.patterns.push_back(std::move(p));
    }
    for (auto &x : j.at("clips"))
        d.clips.push_back({x.at("id"), x.at("patternId"), readBeat(x.at("start")),
                           readBeat(x.at("length")), x.value("row", 0), x.value("muted", false),
                           x.value("channelId", std::string{})});
    for (std::size_t i = 0; i < d.clips.size(); ++i) {
        auto &v = j["clips"][i];
        auto &c = d.clips[i];
        if (v.contains("sourceOffset"))
            c.sourceOffset = readBeat(v.at("sourceOffset"));
        if (v.contains("loopLength"))
            c.loopLength = readBeat(v.at("loopLength"));
        c.repeat = v.value("repeat", false);
        c.audioSource = v.value("audioSource", false);
        if(v.contains("sliceGroup") || v.contains("repeatPhase")){
            if(version<clipSlicesProjectVersion)throw std::runtime_error("Invalid clip slice version");
            c.sliceGroup=v.value("sliceGroup",std::string{});
            if(v.contains("repeatPhase"))c.repeatPhase=readBeat(v.at("repeatPhase"));
        }
        if (v.contains("channelScoped")) {
            if (version < sharedPatternsProjectVersion || !v.at("channelScoped").is_boolean())
                throw std::runtime_error("Invalid channel-scoped clip");
            c.channelScoped = v.at("channelScoped").get<bool>();
        }
    }
    for (const auto &x : j.at("markers")) {
        auto metric = [&](const char *field, int minimum, int maximum) {
            const auto &value = x.at(field);
            if (!value.is_number_integer() || value.get<double>() < minimum || value.get<double>() > maximum)
                throw std::runtime_error("Invalid marker integer");
            return value.get<int>();
        };
        Marker m{x.at("id"), x.at("type"), x.at("label"), readBeat(x.at("at")),
                 metric("numerator", 1, Marker::maxMeterNumerator),
                 metric("denominator", 1, Marker::maxMeterDenominator),
                 x.at("grouping").get<std::vector<int>>()};
        m.scaleSnap = readSnapFlag(x, "scaleSnap");
        if (x.contains("scaleTemperament")) {
            if (version < markerTemperamentProjectVersion)
                throw std::runtime_error("Marker temperaments require project format 79.");
            m.scaleTemperament = x.at("scaleTemperament").get<std::string>();
        }
        if (version < markerProjectVersion) {
            if (m.type == "scale" || !std::has_single_bit(unsigned(m.denominator)) ||
                x.contains("patternId") || x.contains("channelId") || x.contains("scaleId") ||
                x.contains("scaleRoot") || x.contains("scaleRootOffsetCents") || x.contains("scaleRootOctave") ||
                x.contains("scaleFold") || x.contains("scaleGrid") || x.contains("scaleSpelling") || x.contains("disabledDegrees") ||
                x.contains("scaleAppearance") || x.contains("scaleBuildSource") || x.value("equalRows",false))
                throw std::runtime_error("Scoped, scale and fractional meter markers require project format 52");
        } else {
            m.patternId = x.value("patternId", std::string{});
            m.channelId = x.value("channelId", std::string{});
            m.scaleId = x.value("scaleId", std::string{});
            if (x.contains("scaleRoot")) m.scaleRoot = metric("scaleRoot", 0, 11);
            m.scaleRootOffsetCents = x.value("scaleRootOffsetCents", 0.);
            m.scaleRootOctave = x.value("scaleRootOctave", 4);
            if(x.contains("midiUnisonKey")){
                const auto &key=x.at("midiUnisonKey");
                if(!key.is_number_integer() || std::abs(key.get<double>())>1000000.)
                    throw std::runtime_error("Invalid scale MIDI anchor");
                m.midiUnisonKey=key.get<int>();
            }
            m.scaleFold = x.value("scaleFold", false);
            if (x.contains("scaleGrid")) m.scaleGrid = readPitchGrid(x.at("scaleGrid"), true);
            m.disabledDegrees=readDisabledDegrees(x,m.scaleGrid?&*m.scaleGrid:nullptr);
            if (x.contains("scaleAppearance") || x.contains("scaleBuildSource"))
                readScaleSettings(x,m.scaleGrid ? &*m.scaleGrid : nullptr,m.appearance,m.scaleBuildSource);
            // Early Rank-N builds stored the method ID in the ruler label.
            // Only replace that prefix, keeping the original pitch spelling and offset.
            if (m.scaleBuildSource && m.scaleBuildSource->method==rankScale::name &&
                rankScale::validSize(m.scaleBuildSource->inputs.size())) {
                const auto title=rankScale::displayName(m.scaleBuildSource->inputs.size());
                if (m.label==rankScale::name || m.label.starts_with("Rank-N · "))
                    m.label.replace(0,rankScale::name.size(),title);
                if (m.scaleGrid && m.scaleGrid->scale.name==rankScale::name)
                    m.scaleGrid->scale.name=title;
            }
            m.equalRows=x.value("equalRows",false);
            m.scaleSpelling = x.value("scaleSpelling", std::string{});
            if (!x.contains("scaleRootOctave") && m.type == "scale" && m.scaleId != "custom" && m.scaleGrid) {
                const double root = m.scaleGrid->scale.rootCents;
                const double octave = (root - (m.scaleRoot - 9) * 100. - m.scaleRootOffsetCents) / 1200.;
                if (std::isfinite(octave) && std::abs(octave - std::round(octave)) < 1e-6)
                    m.scaleRootOctave = 4 + static_cast<int>(std::clamp(std::round(octave), -100., 100.));
            }
        }
        if(x.contains("keyboardMode") || x.contains("keyboardLayout") || x.contains("keyboardNotation")) {
            if(version<markerKeyboardProjectVersion || m.type!="scale")
                throw std::runtime_error("Invalid marker keyboard settings.");
            const auto mode=x.value("keyboardMode",0);
            const auto notation=x.value("keyboardNotation",int(PitchNotation::Automatic));
            if(mode<0 || mode>int(MarkerKeyboardMode::WhiteDegrees) || notation<0 || notation>int(PitchNotation::Degree))
                throw std::runtime_error("Invalid marker keyboard settings.");
            m.keyboardMode=MarkerKeyboardMode(mode);
            m.keyboardNotation=PitchNotation(notation);
            if(x.contains("keyboardLayout"))m.keyboardLayout=parseKeyboardLayoutData(x.at("keyboardLayout"));
            if(m.keyboardMode==MarkerKeyboardMode::Custom && !m.keyboardLayout)
                throw std::runtime_error("Invalid marker keyboard settings.");
        }
        if(x.contains("keyboardReferenceEdo")) {
            if(version<markerKeyboardReferenceProjectVersion || m.type!="scale")
                throw std::runtime_error("Invalid marker keyboard reference EDO.");
            m.keyboardReferenceEdo=x.at("keyboardReferenceEdo").get<int>();
        }
        readMarkerMapping(x,m,version);
        if(version<rankMappingVersion && m.mapping.get().followRankGenerator) {
            const auto *resource=findMapping(d,m.mapping.get().scheme);
            if(resource && resource->generators.size()>2)
                throw std::runtime_error("Following multiple generators requires CWV 102.");
        }
        d.markers.push_back(std::move(m));
    }
    if (version >= 3) {
        d.mixer.clear();
        for (auto &m : j.at("mixer"))
            d.mixer.push_back({m.at("gain"), m.at("pan"), m.at("muted"), m.at("solo")});
    } else {
        for (auto &c : d.channels) {
            if (c.mixer < 0 || c.mixer > 32)
                throw std::runtime_error("Invalid legacy mixer route");
            while (d.mixer.size() <= std::size_t(c.mixer))
                d.mixer.push_back(MixerStrip{});
        }
    }
    if (j.contains("mixer"))
        for (std::size_t i = 0; i < d.mixer.size(); ++i) {
            auto &v = j["mixer"][i];
            auto &m = d.mixer[i];
            if (v.contains("effects"))
                for (auto &fx : v["effects"]){
                    m.effects.push_back({version<15 && fx.at("id").get<std::string>().empty()?newId():fx.at("id").get<std::string>(), fx.at("asset"), fx.at("state"),
                                         fx.at("index"), fx.at("enabled")});
                    if(fx.contains("inputRoutes")){
                        const auto &routes=fx.at("inputRoutes");
                        if(!routes.is_array() || routes.size()>31)throw std::runtime_error("Invalid plugin auxiliary input routes");
                        if(version<26 && !routes.empty())throw std::runtime_error("Plugin auxiliary inputs require project format 26");
                        for(const auto &route:routes){
                            const auto &input=route.at("input"),&source=route.at("source");
                            if(!input.is_number_integer() || input.get<std::int64_t>()<0 || input.get<std::uint64_t>()>=UINT32_MAX || !source.is_number_integer() || source.get<std::int64_t>()<1 || source.get<std::uint64_t>()>=d.mixer.size() || !route.at("stableId").is_boolean())throw std::runtime_error("Invalid plugin auxiliary input route");
                            m.effects.back().inputRoutes.push_back({input.get<std::uint32_t>(),source.get<int>(),route.at("stableId").get<bool>()});
                        }
                    }
                }
            MixerStrip defaults;
            m.reverbEnabled=v.value("reverbEnabled",defaults.reverbEnabled);
            m.limiterEnabled=v.value("limiterEnabled",defaults.limiterEnabled);
            m.reverbMix=v.value("reverbMix",defaults.reverbMix);
            m.reverbRoomMs=v.value("reverbRoomMs",defaults.reverbRoomMs);
            m.reverbRt60=v.value("reverbRt60",defaults.reverbRt60);
            m.reverbPreDelayMs=v.value("reverbPreDelayMs",defaults.reverbPreDelayMs);
            m.reverbLowCutHz=v.value("reverbLowCutHz",defaults.reverbLowCutHz);
            m.reverbHighCutHz=v.value("reverbHighCutHz",defaults.reverbHighCutHz);
            m.reverbDamping=v.value("reverbDamping",defaults.reverbDamping);
            m.reverbDetune=v.value("reverbDetune",defaults.reverbDetune);
            m.reverbEarly=v.value("reverbEarly",defaults.reverbEarly);
            m.limiterCeilingDb=v.value("limiterCeilingDb",defaults.limiterCeilingDb);
            m.limiterLookaheadMs=v.value("limiterLookaheadMs",defaults.limiterLookaheadMs);
            m.limiterReleaseMs=v.value("limiterReleaseMs",defaults.limiterReleaseMs);
            m.limiterDriveDb=v.value("limiterDriveDb",defaults.limiterDriveDb);
            MixerStrip builtin;copyBuiltinEffects(m,builtin);if(version<25 && builtin!=defaults)throw std::runtime_error("Built-in reverb and limiter require project format 25");
            m.delayEnabled = v.value("delayEnabled", false);
            m.delayMs = v.value("delayMs", 375.);
            m.delayFeedback = v.value("delayFeedback", .3);
            m.delayMix = v.value("delayMix", .2);
            m.eqEnabled = v.value("eqEnabled", false);
            m.compressorEnabled = v.value("compressorEnabled", false);
            m.thresholdDb = v.value("thresholdDb", -18.);
            m.ratio = v.value("ratio", 4.);
            m.attackMs = v.value("attackMs", 10.);
            m.releaseMs = v.value("releaseMs", 150.);
            m.sidechain = v.value("sidechain", -1);
            if (v.contains("eq")) {
                const auto &bands = v["eq"];
                const auto maximum = version >= extendedEqProjectVersion ? maxEqBands : defaultEqBands;
                const auto minimum = version >= reducedEqProjectVersion ? minEqBands : defaultEqBands;
                if (!bands.is_array() || bands.size() < minimum || bands.size() > maximum)
                    throw std::runtime_error("Invalid EQ band count");
                m.eqBandCount = unsigned(bands.size());
                for (unsigned b = 0; b < m.eqBandCount; ++b)
                    m.eq[b] = {bands[b].at("hz"), bands[b].at("gainDb"), bands[b].at("q")};
            }
        }
    if(version<15)for(const auto &lane:d.automation)
        if(pluginAutomationId(lane.parameter) && effectLocation(d,lane.channelId))throw std::runtime_error("Effect automation requires project format 15");
    if(j.contains("audioComps")){
        if(version<36)throw std::runtime_error("Audio comp recipes require project format 36");
        if(!j["audioComps"].is_array() || j["audioComps"].size()>64)throw std::runtime_error("Invalid audio comp array");
        auto integer=[](const json &v,const char *key){if(!v.at(key).is_number_unsigned())throw std::runtime_error("Invalid audio comp integer");return v.at(key).get<std::uint64_t>();};
        for(const auto &v:j["audioComps"]){
            AudioComp c;c.id=v.at("id");c.name=v.at("name");c.channelId=v.at("channelId");c.patternId=v.at("patternId");c.noteId=v.at("noteId");c.at=readBeat(v.at("at"));const auto rate=integer(v,"rate");if(rate>384000)throw std::runtime_error("Invalid comp rate");c.rate=unsigned(rate);c.frames=integer(v,"frames");c.fadeMs=v.at("fadeMs");c.equalPower=v.at("equalPower");c.fadeEdges=v.at("fadeEdges");c.muteOriginals=v.at("muteOriginals");c.muteChannels=v.at("muteChannels").get<std::vector<std::string>>();
            if(!v.at("takes").is_array() || v.at("takes").size()>512 || !v.at("sections").is_array() || v.at("sections").size()>512)throw std::runtime_error("Invalid comp section array");
            for(const auto &t:v["takes"]){const auto sr=integer(t,"rate");if(sr>384000)throw std::runtime_error("Invalid comp take rate");c.takes.push_back({t.at("id"),t.at("name"),t.at("asset"),unsigned(sr),integer(t,"firstFrame"),integer(t,"frames"),t.at("timelineSeconds")});}
            for(const auto &r:v["sections"])c.sections.push_back({r.at("id"),r.at("takeId"),integer(r,"first"),integer(r,"end"),integer(r,"source"),r.at("gain")});
            validateAudioComp(c);d.audioComps.push_back(std::move(c));
        }
    }
    if(version<mixerBoostProjectVersion && usesMixerBoost(d))
        throw std::runtime_error("Mixer boost above +6.02 dB requires a newer project format");
    if (version<scaleSettingsProjectVersion && requiresScaleSettingsVersion(d))
        throw std::runtime_error("Custom equal divisions require project format 93");
    validate(d);
    // Nominal links need the complete placement and marker timeline. Resolve
    // these only after loading all scopes, never as isolated exact ratios.
    if(hasIntervalMappings(d)) {
        if(before)for(auto &p:d.patterns)if(hasNominalLinks(p)) {
            auto old=std::ranges::find(before->patterns,p.id,&Pattern::id);
            if(old!=before->patterns.end()) {
                for(auto &n:p.notes)for(auto &edge:n.pitchLinks)if(edge.nominal && edge.nominal->binding!=NominalBinding::Fixed) {
                    const auto prior=std::ranges::find(old->notes,n.id,&Note::id);
                    if(prior==old->notes.end())continue;
                    const auto link=std::ranges::find(prior->pitchLinks,edge.source,&PitchLink::source);
                    if(link!=prior->pitchLinks.end() && link->nominal)edge.nominal->mappedCents=link->nominal->mappedCents;
                }
                reconcilePitchLinks(p,*old,d.referenceHz);
            }
        }
        refreshNominalLinks(d,before,nullptr,!before);
        for(const auto &p:d.patterns)if(hasNominalLinks(p))validateAdaptive(p,d.referenceHz);
    }
    return d;
}
Document parseProjectData(json data) {
    return parseProjectDataImpl(std::move(data),nullptr);
}
Document parseEditedProjectData(json data,const Document &before) {
    return parseProjectDataImpl(std::move(data),&before);
}
static std::string readProjectDocument(const std::filesystem::path &path) {
    const auto size = std::filesystem::file_size(path);
    if (size > projectSizeLimit)
        throw std::runtime_error("Project archive exceeds 256 MiB limit");
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Cannot open project");
    auto archive = std::make_unique_for_overwrite<char[]>(static_cast<size_t>(size));
    if (!input.read(archive.get(), static_cast<std::streamsize>(size)) ||
        input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("Cannot open project");
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.get(), static_cast<size_t>(size), 0))
        throw std::runtime_error("Invalid .cwv archive");
    struct End {
        mz_zip_archive *z;
        ~End() {
            mz_zip_reader_end(z);
        }
    } end{&zip};
    int index = mz_zip_reader_locate_file(&zip, "document.json", nullptr, 0);
    mz_zip_archive_file_stat stat{};
    if (index < 0 || !mz_zip_reader_file_stat(&zip, index, &stat) ||
        stat.m_uncomp_size > projectSizeLimit)
        throw std::runtime_error("Missing or oversized document");
    std::string text(static_cast<size_t>(stat.m_uncomp_size), '\0');
    if (!mz_zip_reader_extract_to_mem(&zip, index, text.data(), text.size(), 0))
        throw std::runtime_error("Project CRC/decompression failed");
    return text;
}
static Document readProjectArchive(const std::filesystem::path &path) {
    // Release the ZIP reader and compressed bytes before constructing the JSON tree.
    return parseProjectData(json::parse(readProjectDocument(path)));
}
static bool collectedPath(const std::filesystem::path &path) {
    return path.is_relative() && !path.empty() && *path.begin() == "project-assets";
}
Document loadProject(const std::filesystem::path &path) {
    auto d = readProjectArchive(path);
    // Older projects stored the sampler link in the placement or trigger note.
    std::unordered_map<std::string_view,std::string_view> placedAudio;
    for(const auto &clip:d.clips)
        if(clip.audioSource && !clip.channelId.empty())placedAudio.try_emplace(clip.patternId,clip.channelId);
    std::unordered_map<std::string_view,const Channel *> samplers;
    for(const auto &channel:d.channels)
        if(channel.kind=="sampler" && !channel.asset.empty())samplers.emplace(channel.id,&channel);
    for(auto &pattern:d.patterns) {
        if(!pattern.arrangementOnly || (pattern.audioClip && !pattern.audioClip->channelId.empty()))continue;
        const auto placed=placedAudio.find(pattern.id);
        const auto source=samplers.find(placed==placedAudio.end()?audioClipChannelId(pattern):placed->second);
        if(source!=samplers.end() && (pattern.audioClip || placed!=placedAudio.end() || isLegacyAudioPart(pattern,*source->second)))
            bindAudioClipChannel(pattern,source->second->id);
    }
    for (auto &channel : d.channels) {
        if(channel.kind=="drumpad")forEachDrumAsset(channel.pluginState,[&](std::string &ref){
            const auto sample=pathFromUtf8(ref);
            if(!collectedPath(sample))return;
            for(const auto &part:sample)if(part=="..")throw std::runtime_error("Invalid collected resource path");
            ref=pathToUtf8(std::filesystem::absolute(path.parent_path()/sample).lexically_normal());
        });
        auto asset = pathFromUtf8(channel.asset);
        if ((channel.kind == "sampler" || channel.kind == "sf2") && collectedPath(asset)) {
            for (auto &part : asset)
                if (part == "..")
                    throw std::runtime_error("Invalid collected resource path");
            channel.asset = pathToUtf8(
                std::filesystem::absolute(path.parent_path() / asset).lexically_normal());
        }
    }
    for(auto &comp:d.audioComps)for(auto &take:comp.takes){auto asset=pathFromUtf8(take.asset);if(collectedPath(asset)){for(const auto &part:asset)if(part=="..")throw std::runtime_error("Invalid collected resource path");take.asset=pathToUtf8(std::filesystem::absolute(path.parent_path()/asset).lexically_normal());}}
    for(auto &mask:d.spectralMasks){auto asset=pathFromUtf8(mask.asset);if(collectedPath(asset)){for(const auto &part:asset)if(part=="..")throw std::runtime_error("Invalid collected resource path");mask.asset=pathToUtf8(std::filesystem::absolute(path.parent_path()/asset).lexically_normal());}}
    return d;
}
static void writeProjectArchive(const Document &stored, const std::filesystem::path &temporary) {
    const auto text = documentJson(stored);
    if(text.size()>projectSizeLimit)throw std::runtime_error("Project document exceeds 256 MiB limit");
    const std::string manifest=json{{"formatVersion",requiredProjectVersion(stored)},{"application","Centweave"},{"version","0.4.0"}}.dump();
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        throw std::runtime_error("Cannot create project archive");
    void *data = nullptr;
    size_t size = 0;
    const bool ok = mz_zip_writer_add_mem(&zip, "manifest.json", manifest.data(), manifest.size(), MZ_BEST_SPEED) &&
                    mz_zip_writer_add_mem(&zip, "document.json", text.data(), text.size(), MZ_BEST_SPEED) &&
                    mz_zip_writer_finalize_heap_archive(&zip, &data, &size);
    mz_zip_writer_end(&zip);
    const std::unique_ptr<void, decltype(&mz_free)> archive(data, &mz_free);
    if (!ok) throw std::runtime_error("Project write failed; original preserved");
    if (size > projectSizeLimit) throw std::runtime_error("Project archive exceeds 256 MiB limit");
    std::ofstream output(temporary, std::ios::binary);
    output.write(static_cast<const char *>(archive.get()), static_cast<std::streamsize>(size));
    output.close();
    if (!output) throw std::runtime_error("Project write failed; original preserved");
}
void saveProject(const Document &d, const std::filesystem::path &path, const std::filesystem::path &resourceBase) {
    auto stored = d;
    // Normalize the serialized copy without disturbing running instruments or undo history.
    if (!resourceBase.empty()) normalizeBundledAssets(stored, resourceBase);
    const auto root = std::filesystem::absolute(path.parent_path()).lexically_normal();
    for (auto &channel : stored.channels) {
        if(channel.kind=="drumpad")forEachDrumAsset(channel.pluginState,[&](std::string &ref){
            const auto sample=pathFromUtf8(ref);
            if(!sample.is_absolute())return;
            const auto relative=sample.lexically_normal().lexically_relative(root);
            if(collectedPath(relative))ref=pathToUtf8(relative);
        });
        auto asset = pathFromUtf8(channel.asset);
        if ((channel.kind == "sampler" || channel.kind == "sf2") && asset.is_absolute()) {
            auto relative = asset.lexically_normal().lexically_relative(root);
            if (collectedPath(relative))
                channel.asset = pathToUtf8(relative);
        }
    }
    for(auto &comp:stored.audioComps)for(auto &take:comp.takes){const auto asset=pathFromUtf8(take.asset);if(asset.is_absolute()){const auto relative=asset.lexically_normal().lexically_relative(root);if(collectedPath(relative))take.asset=pathToUtf8(relative);}}
    for(auto &mask:stored.spectralMasks){const auto asset=pathFromUtf8(mask.asset);if(asset.is_absolute()){const auto relative=asset.lexically_normal().lexically_relative(root);if(collectedPath(relative))mask.asset=pathToUtf8(relative);}}
    auto temporary = path;
    temporary += ".tmp";
    writeProjectArchive(stored, temporary);
    auto verification = readProjectArchive(temporary);
    if (!(verification == stored))
        throw std::runtime_error("Project round-trip validation failed");
    if (std::filesystem::exists(path))
        std::filesystem::copy_file(
            path, std::filesystem::path(path.native() + std::filesystem::path(".bak").native()),
            std::filesystem::copy_options::overwrite_existing);
    replaceSavedFile(temporary, path, "Atomic project replacement failed");
}
} // namespace cw
