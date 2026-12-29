// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/DirectPluginThread.h"
#include "plugins/PluginAutomationOrigin.h"
#include "plugins/PluginPitchAdjustment.h"
#include "plugins/PluginModuleSignature.h"
#include "core/Model.h"
#include "core/Paths.h"
#include "platform/Process.h"
#ifndef CW_VST2_X86_WORKER
#include "plugins/RemoteInstrument.h"
#endif
#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
namespace cw {
namespace {
constexpr std::string_view snapshotPrefix="cwv-plugin-state:";
#ifndef CW_VST2_X86_WORKER
constexpr unsigned pluginScanSchema = 1;
constexpr std::uintmax_t maxScanJsonBytes = 512 * 1024;

nlohmann::json readScanJson(const std::filesystem::path &file) {
    std::error_code error;
    const auto bytes = std::filesystem::file_size(file, error);
    if (error || !bytes || bytes > maxScanJsonBytes) return {};
    std::ifstream input(file, std::ios::binary);
    std::string text(static_cast<std::size_t>(bytes), '\0');
    if (!input.read(text.data(), text.size()) || input.peek() != std::char_traits<char>::eof()) return {};
    return nlohmann::json::parse(text, nullptr, false);
}

std::optional<PluginModuleSignature> scanFileSignature(const std::filesystem::path &path) {
    std::error_code error;
    std::filesystem::path binary;
    try {
        binary = std::filesystem::canonical(vst3ModuleBinary(path), error);
    } catch (const std::exception &) {
        return {};
    }
    return error ? std::nullopt : pluginModuleSignature(binary);
}

nlohmann::json scanFileIdentity(const PluginModuleSignature &file) {
    return {{"binary", pathToUtf8(file.binary)}, {"size", file.size},
            {"mtime", file.time.time_since_epoch().count()}};
}

void checkScanCancellation(const std::atomic<bool> *cancel) {
    if (cancel && cancel->load(std::memory_order_acquire))
        throw std::runtime_error("Plugin scan cancelled");
}

struct CleanupScanPath {
    std::filesystem::path path;
    ~CleanupScanPath() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};
#endif

int snapshotVersion(const nlohmann::json &saved){
    const auto &version=saved.at("version");
    if(!version.is_number_integer() || (version!=1 && version!=2 && version!=3))
        throw std::runtime_error("Unsupported plugin snapshot");
    return version.get<int>();
}
std::optional<std::uint32_t> snapshotAudioConfiguration(const nlohmann::json &saved){
    const auto version=snapshotVersion(saved);
    if(version!=3){
        if(saved.contains("audioConfiguration"))throw std::runtime_error("Audio layout requires plugin snapshot version 3");
        return {};
    }
    const auto &id=saved.at("audioConfiguration");
    if(!id.is_number_integer() || id<0 || id>=UINT32_MAX)
        throw std::runtime_error("Invalid saved plugin audio layout");
    return id.get<std::uint32_t>();
}
std::optional<MpeOutputConfig> snapshotMpeOutput(const nlohmann::json &saved){
    const auto version=snapshotVersion(saved);
    if(version==1){
        if(saved.contains("mpeOutput"))throw std::runtime_error("MPE output requires plugin snapshot version 2 or later");
        return {};
    }
    if(version==3 && !saved.contains("mpeOutput"))return {};
    const auto &packed=saved.at("mpeOutput");
    if(!packed.is_number_integer() || packed<0 || packed>UINT32_MAX)
        throw std::runtime_error("Invalid plugin MPE output configuration");
    auto result=MpeOutputConfig::unpack(packed.get<std::uint32_t>());
    if(!result)throw std::runtime_error("Invalid plugin MPE output configuration");
    return result;
}
nlohmann::json parsePluginSnapshot(const std::string &state){
    if(state.size()>128*1024*1024)throw std::runtime_error("Plugin snapshot too large");
    return nlohmann::json::parse(std::string_view(state).substr(snapshotPrefix.size()));
}
using TrebleTable=std::array<double,PluginPitchAdjustment::lastTrebleKey-PluginPitchAdjustment::firstTrebleKey+1>;
double legacyKeyTrim(double cents) {
    constexpr double limit=PluginPitchAdjustment::normalLimit;
    return std::clamp(cents,-limit,limit);
}
PluginPitchAdjustment snapshotPitchAdjustment(const nlohmann::json &saved) {
    const auto field=saved.find("pitchAdjustment");
    if (field==saved.end()) return {};
    PluginPitchAdjustment value{field->at("up").get<double>(),field->at("down").get<double>(),
                                field->value("mappedVst3",false),field->value("clapMidi2",false)};
    if(const auto route=field->find("originalMpe");route!=field->end()) {
        if(!route->is_number_integer() || *route<0 || *route>UINT32_MAX ||
           !(value.originalMpe=MpeOutputConfig::unpack(route->get<std::uint32_t>())))
            throw std::runtime_error("Invalid original MPE output configuration");
    }
    if(const auto keys=field->find("keyCents");keys!=field->end()){
        if(!keys->is_array() || keys->size()!=value.keyCents.size())
            throw std::runtime_error("Invalid per-key pitch table");
        keys->get_to(value.keyCents);
        if(!std::ranges::all_of(value.keyCents,[](double c){return c==legacyKeyTrim(c);}))
            throw std::runtime_error("Invalid per-key pitch table");
    }
    if(const auto high=field->find("trebleKeyCents");high!=field->end()){
        if(!high->is_array() || high->size()!=TrebleTable{}.size() || !field->contains("keyCents"))
            throw std::runtime_error("Invalid treble pitch table");
        const auto table=high->get<TrebleTable>();
        for(std::size_t i=0;i<table.size();++i){
            auto &key=value.keyCents[PluginPitchAdjustment::firstTrebleKey+i];
            if(legacyKeyTrim(table[i])!=key)throw std::runtime_error("Inconsistent treble pitch table");
            key=table[i];
        }
    }
    value.reverseBendOrder=field->value("reverseBendOrder",false);
    value.preferNoteTuning=field->value("preferNoteTuning",false);
    value.pitch79=field->value("pitch79",false);
    value.mts=field->value("mts",false);
    value.centreLossCents=field->value("centreLossCents",0.);
    if (!value.valid()) throw std::runtime_error("Invalid plugin pitch adjustment");
    return value;
}
void setSnapshotPitchAdjustment(nlohmann::json &saved,PluginPitchAdjustment value) {
    if (!value.valid()) throw std::runtime_error("Invalid plugin pitch adjustment");
    if (value==PluginPitchAdjustment{}) saved.erase("pitchAdjustment");
    else {
        auto &field=saved["pitchAdjustment"];
        field={{"up",value.up},{"down",value.down},{"mappedVst3",value.mappedVst3}};
        if(value.hasKeyTrim()){
            // Older hosts can still load this patch with their original ±8¢
            // limits. The extended values replace, never add to, that table.
            auto legacy=value.keyCents;
            std::ranges::transform(legacy,legacy.begin(),legacyKeyTrim);
            field["keyCents"]=legacy;
            if(legacy!=value.keyCents){
                TrebleTable high;
                std::copy_n(value.keyCents.begin()+PluginPitchAdjustment::firstTrebleKey,high.size(),high.begin());
                field["trebleKeyCents"]=high;
            }
        }
        if(value.reverseBendOrder)field["reverseBendOrder"]=true;
        if(value.preferNoteTuning)field["preferNoteTuning"]=true;
        if(value.mts)field["mts"]=true;
        if(value.pitch79)field["pitch79"]=true;
        if(value.clapMidi2)field["clapMidi2"]=true;
        if(value.originalMpe)field["originalMpe"]=value.originalMpe->packed();
        if(value.centreLossCents)field["centreLossCents"]=value.centreLossCents;
    }
}
void setSnapshotHostPitch(nlohmann::json &saved,const HostPitchConfig &config,bool rawNative=false) {
    if(!config.valid())throw std::runtime_error("Invalid host pitch settings");
    auto &data=saved["hostPitch"];
    const bool legacy=rawNative || (data.is_object() && data.value("legacyNative",false));
    data={{"mode",config.mode==HostPitchMode::Resample?"resample":"time"},
          {"voices",config.voices},{"centre",config.centre}};
    if(legacy)data["legacyNative"]=true;
    if(std::ranges::any_of(config.keyOffsets,[](double value){return value!=0;}))data["keys"]=config.keyOffsets;
}
std::string encodeSnapshot(const nlohmann::json &saved) {
    auto result=std::string(snapshotPrefix)+saved.dump();
    if(result.size()>128*1024*1024)throw std::runtime_error("Plugin snapshot too large");
    return result;
}
class SnapshotParameterLookup {
    const std::vector<PluginParameter> &parameters_;
    std::unordered_map<std::uint32_t,const PluginParameter *> byId_;
public:
    explicit SnapshotParameterLookup(const std::vector<PluginParameter> &parameters):parameters_(parameters) {
        if(parameters_.size()<=32)return;
        byId_.reserve(parameters_.size());
        for(const auto &parameter:parameters_)byId_.try_emplace(parameter.id,&parameter);
    }
    const PluginParameter *find(std::uint32_t id) const {
        if(!byId_.empty()){
            const auto found=byId_.find(id);
            return found==byId_.end()?nullptr:found->second;
        }
        const auto found=std::ranges::find(parameters_,id,&PluginParameter::id);
        return found==parameters_.end()?nullptr:&*found;
    }
};
}
#ifndef CW_VST2_X86_WORKER
std::filesystem::path pluginWorkerExecutableFor(const std::filesystem::path &host,const std::filesystem::path &plugin) {
#ifdef _WIN32
    if(pluginFileKind(plugin)=="vst2"){
        std::ifstream file(plugin,std::ios::binary);
        unsigned char dos[64]{};
        if(!file.read(reinterpret_cast<char *>(dos),sizeof dos) || dos[0]!='M' || dos[1]!='Z')
            throw std::runtime_error("The VST2 DLL does not have a Windows PE header");
        const auto offset=std::uint32_t(dos[60])|(std::uint32_t(dos[61])<<8)|(std::uint32_t(dos[62])<<16)|(std::uint32_t(dos[63])<<24);
        unsigned char pe[6]{};
        if(!file.seekg(offset) || !file.read(reinterpret_cast<char *>(pe),sizeof pe) || std::memcmp(pe,"PE\0\0",4)!=0)
            throw std::runtime_error("Invalid VST2 DLL PE header");
        const auto machine=unsigned(pe[4])|(unsigned(pe[5])<<8);
        if(machine==0x8664)return host;
        if(machine!=0x014c)throw std::runtime_error("The VST2 DLL has an unsupported CPU architecture");
        auto helper=host.parent_path()/"CentweaveVST2-x86.exe";
        if(!std::filesystem::is_regular_file(helper))throw std::runtime_error("The 32-bit VST2 worker is missing from the Centweave installation");
        return helper;
    }
#else
    (void)plugin;
#endif
    return host;
}
void scanPluginIsolated(const std::filesystem::path &path, const std::filesystem::path &cache,
                        const std::atomic<bool> *cancel) {
    checkScanCancellation(cancel);
    const auto requested = std::filesystem::absolute(path);
    const auto pathname = pathToUtf8(requested);
    const auto executable = pluginWorkerExecutableFor(currentExecutable(),requested);
    const auto binaryIdentity = scanFileSignature(requested);
    const auto hostIdentity = scanFileSignature(executable);
    nlohmann::json receipt;
    std::filesystem::path receiptPath;
    if (binaryIdentity && hostIdentity) {
        std::uint64_t key = 14695981039346656037ull;
        for (const unsigned char byte : pathname) key = (key ^ byte) * 1099511628211ull;
        receiptPath = cache / ("scan-" + std::to_string(key) + ".receipt.json");
        receipt = {{"schema", pluginScanSchema}, {"ok", true}, {"request", pathname},
                   {"plugin", scanFileIdentity(*binaryIdentity)}, {"host", scanFileIdentity(*hostIdentity)}};
        if (readScanJson(receiptPath) == receipt &&
            scanFileSignature(requested) == binaryIdentity && scanFileSignature(executable) == hostIdentity) {
            checkScanCancellation(cancel);
            return;
        }
    }

    auto directoryPath = std::filesystem::temp_directory_path() / ("CentweavePluginScan-" + newId());
    if (!std::filesystem::create_directory(directoryPath))
        throw std::runtime_error("Cannot create isolated plugin scanner report directory");
    const CleanupScanPath directory{std::move(directoryPath)};
    const CleanupScanPath report{directory.path / "scan.json"};
    checkScanCancellation(cancel);
    const auto scan = runProcess(executable, {"--scan-plugin", pathname, pathToUtf8(report.path)}, 15000, cancel);
    checkScanCancellation(cancel);
    if (scan.cancelled) throw std::runtime_error("Plugin scan cancelled");
    if (!scan.started)
        throw std::runtime_error("Cannot start isolated plugin scanner");
    if (scan.timedOut)
        throw std::runtime_error("Plugin scanner timed out after 15 seconds");
    const auto result = readScanJson(report.path);
    if (scan.exitCode == 1 && result.is_object() && result.contains("ok") && result["ok"] == false &&
        result.contains("error") && result["error"].is_string()) {
        throw std::runtime_error(result["error"].get<std::string>());
    }
    if (scan.exitCode != 0)
        throw std::runtime_error("Plugin scanner exited unexpectedly (code " + std::to_string(scan.exitCode) + ")");
    if (!result.is_object() || !result.contains("ok") || result["ok"] != true ||
        !result.contains("pitchSupport") || !result["pitchSupport"].is_string() ||
        !result.contains("parameters") || !result["parameters"].is_number_unsigned())
        throw std::runtime_error("Plugin scanner returned an invalid report");

    if (binaryIdentity && scanFileSignature(requested) != binaryIdentity)
        throw std::runtime_error("Plugin binary changed during scan");
    if (receiptPath.empty() || scanFileSignature(executable) != hostIdentity) return;
    std::error_code error;
    std::filesystem::create_directories(cache, error);
    if (error) return; // A receipt is optional once the isolated scan succeeds.
    const CleanupScanPath temporary{cache / ("scan-" + newId() + ".tmp")};
    std::ofstream output(temporary.path, std::ios::binary | std::ios::trunc);
    output << receipt.dump();
    output.close();
    checkScanCancellation(cancel);
    if (output) std::filesystem::rename(temporary.path, receiptPath, error);
}
#endif
std::string encodePluginState(const std::vector<std::uint8_t> &data) {
    static const char hex[] = "0123456789abcdef";
    std::string text;
    for (auto x : data) {
        text += hex[x >> 4];
        text += hex[x & 15];
    }
    return text;
}
std::vector<std::uint8_t> decodePluginState(const std::string &text) {
    if (text.size() % 2 || text.size() > 128 * 1024 * 1024)
        throw std::runtime_error("Invalid plugin state");
    auto digit = [](char c) {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        throw std::runtime_error("Invalid plugin state hex");
    };
    std::vector<std::uint8_t> data;
    data.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2)
        data.push_back(digit(text[i]) * 16 + digit(text[i + 1]));
    return data;
}
// Non-processing thread only: native save flushes pending controller updates.
static std::string captureState(IInstrument &plugin,const std::vector<std::uint8_t> &state,bool actual,
                                std::span<const std::uint32_t> pending={}) {
    if(state.size()>64*1024*1024)throw std::runtime_error("Plugin native state too large");
    const auto parameters=actual?plugin.parameters():plugin.projectParameters();
    if(parameters.size()>pluginParameterCapacity)throw std::runtime_error("Plugin parameter snapshot too large");
    std::unordered_set<std::uint32_t> ids;
    nlohmann::json saved={{"version",1},{"native",encodePluginState(state)},{"parameters",nlohmann::json::array()}};
    if(const auto mpe=plugin.mpeOutputConfiguration();mpe && *mpe!=MpeOutputConfig{}){
        if(!mpe->valid())throw std::runtime_error("Invalid plugin MPE output configuration");
        saved["version"]=2;saved["mpeOutput"]=mpe->packed();
    }
    if(const auto configuration=plugin.audioConfiguration()){
        saved["version"]=3;
        saved["audioConfiguration"]=*configuration;
    }
    for(const auto &parameter:parameters) {
        if(!ids.insert(parameter.id).second)throw std::runtime_error("Duplicate plugin snapshot parameter");
        if(parameter.readOnly)continue;
        if(!std::isfinite(parameter.value) || parameter.value<0 || parameter.value>1)throw std::runtime_error("Invalid plugin parameter snapshot");
        auto &entry=saved["parameters"].emplace_back(nlohmann::json{{"id",parameter.id},{"value",parameter.value}});
        if(std::find(pending.begin(),pending.end(),parameter.id)!=pending.end())entry["pending"]=true;
    }
    if (const auto *receiver=dynamic_cast<const PluginPitchReceiver *>(&plugin)) {
        setSnapshotPitchAdjustment(saved,receiver->pitchAdjustment());
        if(const auto &pitch=receiver->hostPitchConfig())setSnapshotHostPitch(saved,*pitch);
    }
    return encodeSnapshot(saved);
}
std::string capturePluginState(IInstrument &plugin){return captureState(plugin,plugin.saveState(),false);}
std::optional<std::string> captureStoppedDirectVst3ShadowState(IInstrument &plugin){
#ifndef CW_VST2_X86_WORKER
    if(auto state=captureStoppedDirectVst3ShadowNativeState(plugin))return captureState(plugin,*state,false);
#else
    (void)plugin;
#endif
    return std::nullopt;
}
std::string capturePluginRestartState(IInstrument &plugin,bool activateLatency){
#ifndef CW_VST2_X86_WORKER
    if(activateLatency && !activateSuspendedVst3LatencyForSnapshot(plugin))
        throw std::runtime_error("VST3 could not activate its pending latency before snapshot");
    deactivateClapForRestartCapture(plugin);
    std::vector<std::uint32_t> pending;
    if(auto native=captureSuspendedVst3State(plugin,pending))return captureState(plugin,*native,false,pending);
#else
    (void)activateLatency;
#endif
    return capturePluginState(plugin);
}
std::string capturePluginActualState(IInstrument &plugin,const std::vector<std::uint8_t> &native){return captureState(plugin,native,true);}
std::optional<MpeOutputConfig> pluginMpeOutputState(const std::string &state){
    return state.starts_with(snapshotPrefix)?snapshotMpeOutput(parsePluginSnapshot(state)):std::nullopt;
}
PluginPitchAdjustment pluginPitchAdjustment(const std::string &state) {
    if (!state.starts_with(snapshotPrefix) || state.find("\"pitchAdjustment\"")==state.npos) return {};
    return snapshotPitchAdjustment(parsePluginSnapshot(state));
}
std::string pluginStateWithPitchAdjustment(const std::string &state,PluginPitchAdjustment value) {
    auto saved=state.starts_with(snapshotPrefix)?parsePluginSnapshot(state):
        nlohmann::json{{"version",1},{"native",state},{"parameters",nlohmann::json::array()}};
    setSnapshotPitchAdjustment(saved,value);
    return encodeSnapshot(saved);
}
std::optional<std::string> pitchCandidateForPatch(const std::string &tested,const std::string &current,
                                                  const std::string &proposal) {
    if (!tested.starts_with(snapshotPrefix) || !current.starts_with(snapshotPrefix) ||
        !proposal.starts_with(snapshotPrefix)) return {};
    if (tested==current) return proposal;
    // Some synths serialize different bytes on consecutive saves. Never
    // install the test copy's native state over a more recent patch.
    auto previous=parsePluginSnapshot(tested);
    auto live=parsePluginSnapshot(current);
    auto candidate=parsePluginSnapshot(proposal);
    if (!live.at("native").is_string() || candidate.at("native")!=previous.at("native"))return {};
    auto native=std::move(live.at("native"));
    live.erase("native");
    previous.erase("native");
    if (previous!=live)return {};
    candidate.at("native")=std::move(native);
    return encodeSnapshot(candidate);
}
std::string pluginStateWithBendRange(const std::string &state,std::uint32_t parameter,double value) {
    if (!state.starts_with(snapshotPrefix) || !(value>0 && value<=1))
        throw std::runtime_error("Invalid pitch bend range edit");
    auto saved=parsePluginSnapshot(state);
    for (auto &entry:saved.at("parameters")) {
        if (entry.at("id")!=parameter) continue;
        entry["value"]=value;
        entry["pending"]=true;
        saved.erase("pitchAdjustment");
        return encodeSnapshot(saved);
    }
    throw std::runtime_error("Pitch bend parameter unavailable");
}
std::string pluginStateWithMpeOutput(const std::string &state,MpeOutputConfig config) {
    if (!state.starts_with(snapshotPrefix) || !config.valid()) throw std::runtime_error("Invalid MPE output configuration");
    auto saved=parsePluginSnapshot(state);
    if (snapshotVersion(saved)==1) saved["version"]=2;
    saved["mpeOutput"]=config.packed();
    saved.erase("pitchAdjustment");
    return encodeSnapshot(saved);
}
std::string pluginStateWithoutMpeOutput(const std::string &state){
    if(!state.starts_with(snapshotPrefix))return state;
    auto saved=parsePluginSnapshot(state);
    if(!snapshotMpeOutput(saved) && !saved.contains("pitchAdjustment"))return state;
    saved.erase("pitchAdjustment");
    saved.erase("mpeOutput");
    if(snapshotVersion(saved)==2)saved["version"]=1;
    return std::string(snapshotPrefix)+saved.dump();
}
std::string pluginStateWithoutPitchAdjustment(const std::string &state) {
    const auto previous=pluginPitchAdjustment(state).originalMpe;
    if(!previous)return pluginStateWithPitchAdjustment(state,{});
    if(*previous==MpeOutputConfig{})return pluginStateWithoutMpeOutput(state);
    return pluginStateWithMpeOutput(state,*previous);
}
std::string pluginStateWithAudioConfiguration(const std::string &state,std::uint32_t configuration){
    if(state.empty() || configuration==UINT32_MAX)
        throw std::runtime_error("A plugin snapshot and a valid audio layout are required");
    auto saved=state.starts_with(snapshotPrefix)?parsePluginSnapshot(state):
        nlohmann::json{{"version",1},{"native",state},{"parameters",nlohmann::json::array()}};
    (void)snapshotMpeOutput(saved);
    (void)snapshotAudioConfiguration(saved);
    saved["version"]=3;
    saved["audioConfiguration"]=configuration;
    return encodeSnapshot(saved);
}
bool pluginStateHasParameterSnapshot(std::string_view state) noexcept{return state.starts_with(snapshotPrefix);}
std::optional<HostPitchConfig> pluginHostPitch(const std::string &state) {
    if(!hasHostPitch(state))return {};
    const auto saved=parsePluginSnapshot(state);
    (void)snapshotVersion(saved);
    const auto &data=saved.at("hostPitch");
    HostPitchConfig config;
    const auto &mode=data.at("mode");
    if(mode=="time")config.mode=HostPitchMode::KeepTime;
    else if(mode!="resample")throw std::runtime_error("Unknown host pitch mode");
    const auto &voices=data.at("voices");
    if(!voices.is_number_unsigned() || voices>HostPitchConfig::maxRealtimeVoices)
        throw std::runtime_error("Invalid host pitch capacity");
    config.voices=voices.get<unsigned>();
    config.centre=data.at("centre").get<double>();
    if(const auto keys=data.find("keys");keys!=data.end()){
        if(!keys->is_array() || keys->size()!=config.keyOffsets.size())
            throw std::runtime_error("Invalid host pitch table");
        keys->get_to(config.keyOffsets);
    }
    if(!config.valid())throw std::runtime_error("Invalid host pitch settings");
    return config;
}
std::string pluginStateWithHostPitch(const std::string &state,std::optional<HostPitchConfig> config) {
    if(!config && !hasHostPitch(state))return state;
    auto saved=state.starts_with(snapshotPrefix)?parsePluginSnapshot(state):
        nlohmann::json{{"version",1},{"native",state},{"parameters",nlohmann::json::array()}};
    (void)snapshotVersion(saved);
    if(config) {
        setSnapshotHostPitch(saved,*config,!state.starts_with(snapshotPrefix));
    }else{
        // Preserve the difference between raw legacy chunks and genuine
        // snapshots from plugins with no published parameters or state.
        const bool legacy=saved.at("hostPitch").value("legacyNative",false);
        saved.erase("hostPitch");
        if(legacy && saved.size()==3 && saved.at("version")==1 &&
           saved.at("parameters").is_array() && saved.at("parameters").empty())
            return saved.at("native").get<std::string>();
    }
    return encodeSnapshot(saved);
}
std::optional<HostPitchConfig> activeHostPitch(const IInstrument &plugin) noexcept {
    if(const auto *p=dynamic_cast<const PluginPitchReceiver *>(&plugin))return p->hostPitchConfig();
    return {};
}
HostPitchStats hostPitchStats(const IInstrument &plugin) noexcept {
    if(const auto *p=dynamic_cast<const PluginPitchReceiver *>(&plugin))return p->pitchStats();
    return {};
}
void prepareHostPitchOffline(IInstrument &plugin,unsigned count) {
    // Growing the voice pool calls the retained native factory again.
    if(auto *p=dynamic_cast<PluginPitchReceiver *>(&plugin);p && p->hostPitchConfig())
        invokePluginControl(plugin,[&]{p->preparePitchOffline(count);});
}
void attachPluginAutomationOrigins(std::string &snapshot,std::span<const PluginAutomationOrigin> origins) {
    if(origins.empty() || !pluginStateHasParameterSnapshot(snapshot))return;
    // The host has just encoded this object. Append a small field without
    // parsing/re-encoding the (potentially multi-MiB) native blob on the UI.
    if(origins.size()>pluginParameterCapacity || snapshot.back()!='}')
        throw std::runtime_error("Invalid mixer automation snapshot");
    auto suffix=nlohmann::json(origins).dump();
    constexpr std::string_view field=",\"mixOrigins\":";
    if(snapshot.size()+field.size()+suffix.size()>128*1024*1024)
        throw std::runtime_error("Plugin snapshot too large");
    snapshot.pop_back();
    snapshot.append(field).append(suffix).push_back('}');
}

void restorePluginState(IInstrument &plugin,const std::string &state) {
    // A stopped graph must rebuild the pool when a host route is enabled.
    // A plain adapter silently ignoring the field would play out of tune.
    if(hasHostPitch(state) && pluginHostPitch(state)!=activeHostPitch(plugin))
        throw std::runtime_error("Host pitch requires a prepared plugin instance");
    auto *receiver=dynamic_cast<PluginPitchReceiver *>(&plugin);
    if(!pluginStateHasParameterSnapshot(state)){
        const auto native=decodePluginState(state);
        if(receiver) receiver->pitchAdjustment_={};
        plugin.loadState(native);
        return;
    }
    const auto saved=parsePluginSnapshot(state);
    const auto mpe=snapshotMpeOutput(saved);
    const auto configuration=snapshotAudioConfiguration(saved);
    if(mpe && !plugin.mpeOutputConfiguration())throw std::runtime_error("Plugin does not support saved MPE output configuration");
    if(!saved.at("parameters").is_array() || saved.at("parameters").size()>pluginParameterCapacity)throw std::runtime_error("Unsupported plugin snapshot");
    struct SavedParameter {std::uint32_t id;double value;bool pending;bool waitForLane=false;};
    std::vector<SavedParameter> values;std::unordered_set<std::uint32_t> ids;
    for(const auto &entry:saved.at("parameters")) {
        if(!entry.at("id").is_number_integer())throw std::runtime_error("Invalid plugin snapshot parameter ID");
        const auto raw=entry.at("id").get<std::uint64_t>();const auto value=entry.at("value").get<double>();
        if(raw>UINT32_MAX || !std::isfinite(value) || value<0 || value>1 || !ids.insert(std::uint32_t(raw)).second)throw std::runtime_error("Invalid plugin snapshot parameter");
        const auto pending=entry.find("pending");
        if(pending!=entry.end() && !pending->is_boolean())throw std::runtime_error("Invalid pending plugin parameter flag");
        values.push_back({std::uint32_t(raw),value,pending!=entry.end() && pending->get<bool>()});
    }
    const auto native=decodePluginState(saved.at("native").get<std::string>());
    const auto adjustment=snapshotPitchAdjustment(saved);
    if (receiver) receiver->pitchAdjustment_=adjustment;
    else if (adjustment!=PluginPitchAdjustment{}) throw std::runtime_error("Plugin cannot restore pitch adjustment");
    if(configuration)plugin.loadStateWithAudioConfiguration(native,*configuration);
    else plugin.loadState(native);
    const auto restored=plugin.parameters();
    const SnapshotParameterLookup restoredById{restored};
    if(const auto origins=saved.find("mixOrigins");origins!=saved.end()){
        if(!origins->is_array() || origins->size()>pluginParameterCapacity)
            throw std::runtime_error("Invalid mixer automation origins");
        std::unordered_map<std::uint32_t,double> baseline;
        for(const auto &origin:*origins){
            if(!origin.is_array() || origin.size()!=2 || !origin[0].is_number_unsigned() ||
               origin[0].get<std::uint64_t>()>UINT32_MAX || !origin[1].is_number())
                throw std::runtime_error("Invalid mixer automation origin");
            const auto value=origin[1].get<double>();
            if(!std::isfinite(value) || value<0 || value>1 ||
               !baseline.emplace(origin[0].get<std::uint32_t>(),value).second)
                throw std::runtime_error("Invalid mixer automation value");
        }
        for(auto &parameter:values){
            const auto origin=baseline.find(parameter.id);
            if(origin==baseline.end() || parameter.pending)continue;
#ifndef CW_VST2_X86_WORKER
            // A process-only CLAP parameter must receive its normal first
            // render event. A silent dummy block would advance the effect.
            if(!canPrimeClapAutomation(plugin,parameter.id)){
                // The generic snapshot can contain the last read-back of the
                // lane, even when the native chunk kept the original preset.
                parameter.waitForLane=true;
                continue;
            }
#endif
            parameter.value=origin->second;
        }
    }
    bool applied=false;unsigned queued=0;
    for(auto &parameter:values) {
        const auto *found=restoredById.find(parameter.id);
        if(!found)throw std::runtime_error("Saved plugin parameter unavailable");
        // Old snapshots can contain meter values. The plugin owns those
        // outputs and computes them from its audio, so accept the receipt.
        if(found->readOnly){
            if(parameter.pending)throw std::runtime_error("Read-only plugin parameter cannot have a pending edit");
            continue;
        }
        if(!std::isfinite(found->value) || found->value<0 || found->value>1)throw std::runtime_error("Saved plugin parameter unavailable");
        if(parameter.waitForLane)continue;
        if(parameter.pending || std::abs(found->value-parameter.value)>1e-5){
            const auto accepted=plugin.applyProjectParameter(parameter.id,parameter.value);
            if(!accepted || !std::isfinite(*accepted) || *accepted<0 || *accepted>1)
                throw std::runtime_error("Plugin rejected snapshot parameter ID "+std::to_string(parameter.id));
            parameter.value=*accepted;
            applied=true;
            // Adapter edit queues hold 127 pending updates. Drain smaller
            // batches on this exclusive non-audio owner during restoration.
            if(++queued==64){plugin.flushRestoredParameterEdits();queued=0;}
        }
    }
    if(applied) {
        if(queued)plugin.flushRestoredParameterEdits(); // Drain the final partial batch off audio.
        const auto current=plugin.parameters();
        const SnapshotParameterLookup currentById{current};
        for(const auto &parameter:values) {
            const auto *found=currentById.find(parameter.id);
            if(!found || (!found->readOnly &&
                (!std::isfinite(found->value) || (!parameter.waitForLane && std::abs(found->value-parameter.value)>1e-5))))
                throw std::runtime_error("Plugin parameter snapshot restore failed for ID "+std::to_string(parameter.id));
        }
    }
    plugin.setMidiControlPreparation(true);
    plugin.setMidiControlPreparation(false);
    if((mpe || plugin.mpeOutputConfiguration()) && !plugin.configureMpeOutput(mpe.value_or(MpeOutputConfig{})))throw std::runtime_error("Plugin rejected saved MPE output configuration");
}
std::unique_ptr<IInstrument> makePlugin(const std::filesystem::path &path, double sr, int index,
                                        const std::string &state) {
    return makePlaybackPlugin(path,sr,index,state,512);
}
static std::unique_ptr<IInstrument> makeNativePlaybackPlugin([[maybe_unused]] std::string_view kind,
        const std::filesystem::path &path,double sr,int index,const std::string &state,
        std::uint32_t bridgeFrames,const std::atomic<bool> *stop) {
    if(auto config=pluginHostPitch(state)){
        // Send an unbent key to each private copy. Never compound the old
        // wheel/scale/MTS adjustments with the audio-domain correction.
        auto dry=pluginStateWithoutMpeOutput(pluginStateWithHostPitch(state,{}));
        return makeHostPitchInstrument(sr,*config,[path,sr,index,dry=std::move(dry),bridgeFrames]{
            if(pluginFileKind(path)=="vst2")return makeVst2FromState(path,sr,index,dry,true);
            return makePlaybackPlugin(path,sr,index,dry,bridgeFrames);
        },state,stop);
    }
#ifdef CW_VST2_X86_WORKER
    auto instrument=makeVst2FromState(path,sr,index,state);
#else
    auto instrument=kind=="vst2"?makeVst2FromState(path,sr,index,state):kind=="clap"?makeClap(path,sr,index):makeVst3(path,sr,index);
    if (kind!="vst2" && !state.empty())
        restorePluginState(*instrument,state);
#endif
    instrument->setMidiControlPreparation(true);
    instrument->setMidiControlPreparation(false);
    return instrument;
}
std::unique_ptr<IInstrument> makePlaybackPlugin(const std::filesystem::path &path,double sr,int index,
                                                const std::string &state,std::uint32_t bridgeFrames,
                                                const std::atomic<bool> *stop) {
    const auto kind=pluginFileKind(path);
#ifdef CW_VST2_X86_WORKER
    if(kind!="vst2")throw std::runtime_error("This worker only loads 32-bit VST2 modules");
#else
#ifdef _WIN32
    if(kind=="vst2"){
        const auto host=currentExecutable();
        if(pluginWorkerExecutableFor(host,path)!=host)return makeRemotePlugin(host,path,sr,index,state,bridgeFrames);
#ifdef _WIN64
        // Hold the reservation until all private voices and the wrapper
        // have been built. The synchronous call only borrows the stop flag.
        if(auto owner=GuiVst2Scope::legacyOwner(path))
            return owner->invoke([&]{return makeNativePlaybackPlugin(kind,path,sr,index,state,bridgeFrames,stop);});
#endif
    }
#endif
#endif
    return makeNativePlaybackPlugin(kind,path,sr,index,state,bridgeFrames,stop);
}
} // namespace cw
