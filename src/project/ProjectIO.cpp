// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/PluginAutomationTarget.h"
#include "core/EffectAutomationTarget.h"
#include "core/EqAutomationTarget.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include <fstream>
#include <miniz.h>
#include <nlohmann/json.hpp>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
namespace cw {
using nlohmann::json;
static json beatJson(Beat b) {
    return json{{"n", std::to_string(b.numerator)}, {"d", std::to_string(b.denominator)}};
}
static Beat readBeat(const json &j) {
    return Beat(std::stoll(j.at("n").get<std::string>()), std::stoll(j.at("d").get<std::string>()));
}
std::string documentJson(const Document &d) {
    validate(d);
    json j = {{"formatVersion", 25},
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
    j["tempo"] = json::array();
    for (auto &point : d.tempo)
        j["tempo"].push_back({{"id", point.id}, {"at", beatJson(point.at)}, {"bpm", point.bpm}, {"linearToNext",point.linearToNext}});
    j["automation"] = json::array();
    for (auto &lane : d.automation) {
        json points = json::array();
        for (auto &p : lane.points)
            points.push_back({{"id", p.id}, {"at", beatJson(p.at)}, {"value", p.value}});
        j["automation"].push_back({{"id", lane.id},
                                   {"channelId", lane.channelId},
                                   {"parameter", lane.parameter},
                                   {"enabled", lane.enabled},
                                   {"step", lane.step},
                                   {"points", points}});
    }
    j["loopRange"] = d.loopRange;
    j["loopStart"] = beatJson(d.loopStart);
    j["loopEnd"] = beatJson(d.loopEnd);
    j["tuning"] = {{"mode", d.tuning.mode},
                   {"name", d.tuning.name},
                   {"intervals", d.tuning.intervals},
                   {"rootCents", d.tuning.rootCents}};
    if (d.tuning.keyboardMapping) {
        const auto &m = *d.tuning.keyboardMapping;
        json degrees = json::array();
        for (auto degree : m.degrees)
            degrees.push_back(degree ? json(*degree) : json(nullptr));
        j["tuning"]["keyboardMapping"] = {{"size", m.size},
                                          {"firstKey", m.firstKey},
                                          {"lastKey", m.lastKey},
                                          {"middleKey", m.middleKey},
                                          {"referenceKey", m.referenceKey},
                                          {"referenceHz", m.referenceHz},
                                          {"formalOctave", m.formalOctave},
                                          {"degrees", degrees}};
    }
    j["mixer"] = json::array();
    for (auto &m : d.mixer) {
        json eq = json::array();
        for (auto &b : m.eq)
            eq.push_back({{"hz", b.hz}, {"gainDb", b.gainDb}, {"q", b.q}});
        json effects = json::array();
        for (auto &fx : m.effects)
            effects.push_back({{"id", fx.id},
                               {"asset", fx.asset},
                               {"state", fx.state},
                               {"index", fx.index},
                               {"enabled", fx.enabled}});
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
    for (auto &c : d.channels)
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
                                   {"resamplingQuality", c.sampler.resamplingQuality}}}});
    for (auto &p : d.patterns) {
        json jp = {{"id", p.id}, {"name", p.name}, {"notes", json::array()}};
        for (auto &n : p.notes) {
            json pitch = {
                {"binding", n.pitch.binding == PitchBinding::AbsoluteHz ? "absolute" : "relative"},
                {"value", n.pitch.value}};
            if (n.pitch.exactRatio)
                pitch["ratio"] = {{"n", n.pitch.exactRatio->numerator},
                                  {"d", n.pitch.exactRatio->denominator}};
            jp["notes"].push_back({{"id", n.id},
                                   {"start", beatJson(n.start)},
                                   {"duration", beatJson(n.duration)},
                                   {"pitch", pitch},
                                   {"velocity", n.velocity},
                                   {"glideCents", n.glideCents},
                                   {"glideBeats", n.glideBeats},
                                   {"channelId", n.channelId}});
            jp["notes"].back()["pitchCurve"]=json::array();
            for(const auto &point:n.pitchCurve)jp["notes"].back()["pitchCurve"].push_back({{"at",beatJson(point.at)},{"cents",point.cents},{"stepToNext",point.stepToNext}});
            for(auto pair:{std::pair{"pressureCurve",&n.pressureCurve},std::pair{"brightnessCurve",&n.brightnessCurve}}){auto &array=jp["notes"].back()[pair.first];array=json::array();for(const auto &point:*pair.second)array.push_back({{"at",beatJson(point.at)},{"value",point.value},{"stepToNext",point.stepToNext}});}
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
                              {"repeat", c.repeat}});
    for (auto &m : d.markers)
        j["markers"].push_back({{"id", m.id},
                                {"type", m.type},
                                {"label", m.label},
                                {"at", beatJson(m.at)},
                                {"numerator", m.numerator},
                                {"denominator", m.denominator},
                                {"grouping", m.grouping}});
    return j.dump(2);
}
static Document parseDocument(const std::string &text) {
    auto j = json::parse(text);
    auto version = j.at("formatVersion").get<int>();
    if(version<23) for(const auto &pattern:j.at("patterns")) for(const auto &note:pattern.at("notes")) for(const auto *name:{"pitchCurve","pressureCurve","brightnessCurve"}) if(note.contains(name)) for(const auto &point:note.at(name)) if(point.value("stepToNext",false)) throw std::runtime_error("Step note curves require project format 23");
    if (version < 1 || version > 25)
        throw std::runtime_error("Unsupported project version; original file preserved");
    Document d;
    d.bpm = j.at("bpm");
    d.referenceHz = j.at("referenceHz");
    d.masterGain = j.at("masterGain");
    d.edo = j.at("edo");
    if (version >= 4) {
        auto &t = j.at("tuning");
        d.tuning = {t.at("mode"), t.at("name"), t.at("intervals").get<std::vector<std::string>>(),
                    t.at("rootCents")};
    }
    if (version >= 12 && j["tuning"].contains("keyboardMapping")) {
        const auto &v = j["tuning"]["keyboardMapping"];
        for (auto field :
             {"size", "firstKey", "lastKey", "middleKey", "referenceKey", "formalOctave"})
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
            m.degrees.push_back(degree.is_null() ? std::nullopt
                                                 : std::optional<int>(degree.get<int>()));
        }
        d.tuning.keyboardMapping = std::move(m);
    }
    d.loopRange = j.value("loopRange", false);
    if (j.contains("loopStart")) {
        d.loopStart = readBeat(j.at("loopStart"));
        d.loopEnd = readBeat(j.at("loopEnd"));
    }
    if (j.contains("tempo"))
        for (auto &v : j["tempo"]) {
            const bool linear=v.value("linearToNext",false);
            if(version<17 && linear)throw std::runtime_error("Linear tempo requires project format 17");
            d.tempo.push_back({v.at("id"), readBeat(v.at("at")), v.at("bpm"),linear});
        }
    if (j.contains("automation"))
        for (auto &v : j["automation"]) {
            AutomationLane lane{v.at("id"), v.at("channelId"), v.at("parameter"), v.at("enabled"),
                                v.at("step")};
            if(version<16 && eqAutomationTarget(lane.parameter))throw std::runtime_error("EQ automation requires project format 16");
            if(version<14 && pluginAutomationId(lane.parameter))throw std::runtime_error("Plugin automation requires project format 14");
            if (version < 13 && lane.channelId.empty())
                throw std::runtime_error("Master automation requires project format 13");
            for (auto &point : v.at("points"))
                lane.points.push_back(
                    {point.at("id"), readBeat(point.at("at")), point.at("value")});
            d.automation.push_back(std::move(lane));
        }
    d.timeSnap = j.at("timeSnap");
    d.pitchSnap = j.at("pitchSnap");
    d.channels.clear();
    d.patterns.clear();
    d.clips.clear();
    for (auto &x : j.at("channels")) {
        d.channels.push_back({x.at("id"), x.at("name"), x.at("kind"), x.at("asset"), x.at("bank"),
                              x.at("preset"), x.at("mixer"), x.at("gain"), x.at("pan"),
                              x.at("muted")});
        d.channels.back().pluginState = x.value("pluginState", std::string{});
        d.channels.back().pluginOutputRoutes=x.value("pluginOutputRoutes",std::vector<int>{});
        d.channels.back().pluginOutputIds=x.value("pluginOutputIds",std::vector<std::uint32_t>{});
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
            if(version<24 && c.sampler.resamplingQuality!=0)throw std::runtime_error("Sinc resampling requires project format 24");
        }
    }
    for (auto &x : j.at("patterns")) {
        Pattern p;
        p.id = x.at("id");
        p.name = x.at("name");
        for (auto &y : x.at("notes")) {
            auto &z = y.at("pitch");
            auto binding = z.at("binding").get<std::string>();
            if (binding != "absolute" && binding != "relative")
                throw std::runtime_error("Unknown pitch binding");
            Pitch pitch{binding == "absolute" ? PitchBinding::AbsoluteHz
                                              : PitchBinding::RelativeToReference,
                        z.at("value"),
                        {}};
            if (z.contains("ratio"))
                pitch.exactRatio = Ratio{z["ratio"].at("n"), z["ratio"].at("d")};
            p.notes.push_back({y.at("id"), readBeat(y.at("start")), readBeat(y.at("duration")),
                               pitch, y.at("velocity"), y.at("channelId"),
                               y.value("glideCents", 0.), y.value("glideBeats", 1.)});
            for(auto pair:{std::pair{"pressureCurve",&p.notes.back().pressureCurve},std::pair{"brightnessCurve",&p.notes.back().brightnessCurve}})if(y.contains(pair.first)){
                const auto &array=y.at(pair.first);if(!array.is_array() || array.size()>4096)throw std::runtime_error("Invalid expression curve array");
                if(version<22 && !array.empty())throw std::runtime_error("Normalized expression curves require project format 22");
                for(const auto &point:array)pair.second->push_back({readBeat(point.at("at")),point.at("value"),point.value("stepToNext",false)});
            }
            if(y.contains("pitchCurve")){
                if(version<21 && !y["pitchCurve"].empty())throw std::runtime_error("Pitch curves require project format 21");
                if(!y["pitchCurve"].is_array() || y["pitchCurve"].size()>4096)throw std::runtime_error("Invalid pitch curve array");
                for(const auto &point:y["pitchCurve"])p.notes.back().pitchCurve.push_back({readBeat(point.at("at")),point.at("cents"),point.value("stepToNext",false)});
            }
        }
        d.patterns.push_back(p);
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
    }
    for (auto &x : j.at("markers"))
        d.markers.push_back({x.at("id"), x.at("type"), x.at("label"), readBeat(x.at("at")),
                             x.at("numerator"), x.at("denominator"),
                             x.at("grouping").get<std::vector<int>>()});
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
                for (auto &fx : v["effects"])
                    m.effects.push_back({version<15 && fx.at("id").get<std::string>().empty()?newId():fx.at("id").get<std::string>(), fx.at("asset"), fx.at("state"),
                                         fx.at("index"), fx.at("enabled")});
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
                if (v["eq"].size() != 3)
                    throw std::runtime_error("Invalid EQ band count");
                for (int b = 0; b < 3; ++b)
                    m.eq[b] = {v["eq"][b].at("hz"), v["eq"][b].at("gainDb"), v["eq"][b].at("q")};
            }
        }
    if(version<15)for(const auto &lane:d.automation)
        if(pluginAutomationId(lane.parameter) && effectLocation(d,lane.channelId))throw std::runtime_error("Effect automation requires project format 15");
    validate(d);
    return d;
}
static Document readProjectArchive(const std::filesystem::path &path) {
    if (std::filesystem::file_size(path) > 64 * 1024 * 1024)
        throw std::runtime_error("Project exceeds MVP size limit");
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Cannot open project");
    std::vector<char> archive((std::istreambuf_iterator<char>(input)), {});
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0))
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
        stat.m_uncomp_size > 16 * 1024 * 1024)
        throw std::runtime_error("Missing or oversized document");
    std::string text(static_cast<size_t>(stat.m_uncomp_size), '\0');
    if (!mz_zip_reader_extract_to_mem(&zip, index, text.data(), text.size(), 0))
        throw std::runtime_error("Project CRC/decompression failed");
    return parseDocument(text);
}
static bool collectedPath(const std::filesystem::path &path) {
    return path.is_relative() && !path.empty() && *path.begin() == "project-assets";
}
Document loadProject(const std::filesystem::path &path) {
    auto d = readProjectArchive(path);
    for (auto &channel : d.channels) {
        auto asset = pathFromUtf8(channel.asset);
        if ((channel.kind == "sampler" || channel.kind == "sf2") && collectedPath(asset)) {
            for (auto &part : asset)
                if (part == "..")
                    throw std::runtime_error("Invalid collected resource path");
            channel.asset = pathToUtf8(
                std::filesystem::absolute(path.parent_path() / asset).lexically_normal());
        }
    }
    return d;
}
void saveProject(const Document &d, const std::filesystem::path &path) {
    auto stored = d;
    const auto root = std::filesystem::absolute(path.parent_path()).lexically_normal();
    for (auto &channel : stored.channels) {
        auto asset = pathFromUtf8(channel.asset);
        if ((channel.kind == "sampler" || channel.kind == "sf2") && asset.is_absolute()) {
            auto relative = asset.lexically_normal().lexically_relative(root);
            if (collectedPath(relative))
                channel.asset = pathToUtf8(relative);
        }
    }
    auto text = documentJson(stored);
    auto temporary = path;
    temporary += ".tmp";
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        throw std::runtime_error("Cannot create project archive");
    const std::string manifest =
        "{\"formatVersion\":25,\"application\":\"Centweave\",\"version\":\"0.4.0\"}";
    bool ok = mz_zip_writer_add_mem(&zip, "manifest.json", manifest.data(), manifest.size(),
                                    MZ_BEST_SPEED) &&
              mz_zip_writer_add_mem(&zip, "document.json", text.data(), text.size(), MZ_BEST_SPEED);
    void *data = nullptr;
    size_t size = 0;
    if (ok)
        ok = mz_zip_writer_finalize_heap_archive(&zip, &data, &size);
    mz_zip_writer_end(&zip);
    if (ok) {
        std::ofstream output(temporary, std::ios::binary);
        output.write(static_cast<const char *>(data), size);
        output.flush();
        ok = bool(output);
    }
    mz_free(data);
    if (!ok)
        throw std::runtime_error("Project write failed; original preserved");
    auto verification = readProjectArchive(temporary);
    if (!(verification == stored))
        throw std::runtime_error("Project round-trip validation failed");
    if (std::filesystem::exists(path))
        std::filesystem::copy_file(
            path, std::filesystem::path(path.native() + std::filesystem::path(".bak").native()),
            std::filesystem::copy_options::overwrite_existing);
#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Atomic project replacement failed");
#else
    std::filesystem::rename(temporary, path);
#endif
}
} // namespace cw
