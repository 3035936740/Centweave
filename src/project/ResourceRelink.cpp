#include "instruments/sampler/SampleAsset.h"
#include "instruments/drumpads/DrumPadInstrument.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/ResourceRelink.h"
#include "analysis/SpectralSource.h"
#include "core/Paths.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "plugins/RemoteInstrument.h"
#include <algorithm>
#include <cctype>
#include <unordered_set>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
namespace cw {
namespace {
void checkCancel(const std::atomic<bool> *cancel){if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("Resource operation cancelled");}
std::string lower(std::string value){for(auto &ch:value)ch=char(std::tolower(static_cast<unsigned char>(ch)));return value;}
bool sameFilename(const std::filesystem::path &a,const std::filesystem::path &b){
#ifdef _WIN32
    const auto x=a.filename().wstring(),y=b.filename().wstring();return CompareStringOrdinal(x.c_str(),int(x.size()),y.c_str(),int(y.size()),TRUE)==CSTR_EQUAL;
#else
    return lower(pathToUtf8(a.filename()))==lower(pathToUtf8(b.filename()));
#endif
}
const SpectralMaskEdit *maskFor(const Document &d,const std::string &id){for(const auto &mask:d.spectralMasks)if(mask.id==id)return &mask;return nullptr;}
const Channel *channelFor(const Document &d,const std::string &id){for(const auto &channel:d.channels)if(channel.id==id)return &channel;return nullptr;}
const PluginSlot *effectFor(const Document &d,const std::string &id){for(const auto &bus:d.mixer)for(const auto &effect:bus.effects)if(effect.id==id)return &effect;return nullptr;}
bool sameOwner(const Channel &a,const Channel &b){return a.id==b.id && a.kind==b.kind && a.asset==b.asset && a.bank==b.bank && a.preset==b.preset && a.sampler==b.sampler && a.pluginState==b.pluginState && a.pluginOutputRoutes==b.pluginOutputRoutes && a.pluginOutputIds==b.pluginOutputIds && a.vst3OutputIdentities==b.vst3OutputIdentities;}
bool sameOwner(const PluginSlot &a,const PluginSlot &b){return a.id==b.id && a.asset==b.asset && a.state==b.state && a.index==b.index;}
const CompTake *compTakeFor(const Document &d,const std::string &id){for(const auto &comp:d.audioComps)for(const auto &take:comp.takes)if(take.id==id)return &take;return nullptr;}
bool pluginKind(const std::string &kind){return isPluginKind(kind);}
}
std::vector<ProjectResource> projectResourceReferences(const Document &d,const std::filesystem::path &base){
    std::vector<ProjectResource> result;
    auto append=[&](ResourceTarget target,const std::string &id,const std::string &name,const std::string &kind,const std::string &reference){
        const auto path=pathFromUtf8(reference);result.push_back({target,id,name,kind,reference,(path.is_absolute()?path:base/path).lexically_normal()});
    };
    for(const auto &channel:d.channels){
        if(channel.kind=="drumpad"){
            std::unordered_set<std::string> seen;
            const auto kit=readDrumKit(channel.pluginState);
            for(const auto &pad:kit.pads)for(const auto &l:pad.layers)
                if(!l.asset.empty() && seen.insert(l.asset).second)
                    append(ResourceTarget::DrumSample,channel.id,channel.name+" / "+pad.name,"sampler",l.asset);
        }else if(channel.kind!="raster" && channel.kind!="additive" && !(channel.kind=="sampler" && channel.asset.empty()))
            append(ResourceTarget::Instrument,channel.id,channel.name,channel.kind,channel.asset);
    }
    for(const auto &comp:d.audioComps)for(const auto &take:comp.takes)append(ResourceTarget::CompTake,take.id,comp.name+" / "+take.name,"sampler",take.asset);
    for(const auto &mask:d.spectralMasks)append(ResourceTarget::SpectralMask,mask.id,"Spectral mask","sampler",mask.asset);
    for(std::size_t i=0;i<d.mixer.size();++i)for(const auto &effect:d.mixer[i].effects){
        auto extension=lower(pathToUtf8(pathFromUtf8(effect.asset).extension()));
        append(ResourceTarget::Effect,effect.id,i?"Insert "+std::to_string(i):"Master",extension.empty()?"unknown":extension.substr(1),effect.asset);
    }
    return result;
}
std::vector<ProjectResource> auditProjectResources(std::vector<ProjectResource> resources,const std::atomic<bool> *cancel){
    for(auto &r:resources){checkCancel(cancel);std::error_code error;const auto status=std::filesystem::status(r.resolved,error);
        if(error && error!=std::errc::no_such_file_or_directory){r.status=ResourceStatus::Unavailable;r.error=error.message();}
        else if(std::filesystem::is_regular_file(status) || (r.kind=="vst3" && std::filesystem::is_directory(status))){r.status=ResourceStatus::Found;r.error.clear();}
        else {r.status=ResourceStatus::Missing;r.error.clear();}
    }return resources;
}
ResourceSearchResult findResourceCandidates(const ProjectResource &resource,const std::filesystem::path &folder,const std::atomic<bool> *cancel,std::size_t maxEntries){
    if(maxEntries<1 || maxEntries>100000)throw std::invalid_argument("Invalid resource search limit");
    checkCancel(cancel);ResourceSearchResult result;std::error_code error;
    if(pathFromUtf8(resource.reference).filename().empty())throw std::runtime_error("Resource has no filename; choose a replacement directly");
    if(!std::filesystem::is_directory(folder,error) || error)throw std::runtime_error("Resource search folder is unavailable");
    std::filesystem::recursive_directory_iterator it(folder,std::filesystem::directory_options::skip_permission_denied,error),end;
    if(error)throw std::runtime_error("Cannot enumerate resource search folder");
    for(;it!=end;it.increment(error)){
        checkCancel(cancel);if(error){++result.skipped;error.clear();continue;}
        if(result.visited>=maxEntries){result.truncated=true;break;}++result.visited;
        if(it.depth()>=16){it.disable_recursion_pending();result.truncated=true;}
        std::error_code typeError;const auto directory=it->is_directory(typeError);
        if(typeError){++result.skipped;continue;}
        if(sameFilename(it->path(),pathFromUtf8(resource.reference)) && (it->is_regular_file(typeError) || (resource.kind=="vst3" && directory))){
            result.candidates.push_back(std::filesystem::absolute(it->path()).lexically_normal());if(directory)it.disable_recursion_pending();
            if(result.candidates.size()==128){result.truncated=true;break;}
        }
    }
    std::sort(result.candidates.begin(),result.candidates.end());return result;
}
ResourceRelinkPlan planResourceRelink(const Document &d,const ProjectResource &r,const std::filesystem::path &replacement){
    if(replacement.empty() || !replacement.is_absolute())throw std::invalid_argument("Choose an absolute replacement path");
    ResourceRelinkPlan plan;plan.resource=r;plan.replacement=replacement.lexically_normal();
    if(r.target==ResourceTarget::Instrument){const auto *owner=channelFor(d,r.ownerId);if(!owner || owner->asset!=r.reference || owner->kind!=r.kind)throw std::runtime_error("Resource owner changed; refresh the list");plan.expected=*owner;}
    else if(r.target==ResourceTarget::DrumSample){
        const auto *owner=channelFor(d,r.ownerId);
        bool found=false;
        if(owner && owner->kind=="drumpad" && !r.reference.empty()){
            const auto kit=readDrumKit(owner->pluginState);
            for(const auto &pad:kit.pads)for(const auto &l:pad.layers)found|=l.asset==r.reference;
        }
        if(!found)throw std::runtime_error("Drum sample changed; refresh the list");
        plan.expected=*owner;
    }
    else if(r.target==ResourceTarget::CompTake){const auto *owner=compTakeFor(d,r.ownerId);if(!owner || owner->asset!=r.reference)throw std::runtime_error("Resource owner changed; refresh the list");plan.expected=*owner;}
    else if(r.target==ResourceTarget::SpectralMask){const auto *owner=maskFor(d,r.ownerId);if(!owner || owner->asset!=r.reference)throw std::runtime_error("Resource owner changed; refresh the list");plan.expected=*owner;}
    else {const auto *owner=effectFor(d,r.ownerId);if(!owner || owner->asset!=r.reference)throw std::runtime_error("Resource owner changed; refresh the list");plan.expected=*owner;}
    return plan;
}
void validateResourceRelink(const ResourceRelinkPlan &plan,const std::filesystem::path &workerExecutable,const std::atomic<bool> *cancel){
    checkCancel(cancel);const auto &r=plan.resource;
    if(!std::filesystem::is_regular_file(plan.replacement) && !(r.kind=="vst3" && std::filesystem::is_directory(plan.replacement)))throw std::runtime_error("Replacement resource is unavailable");
    if(r.target==ResourceTarget::SpectralMask){
        const auto &owner=std::get<SpectralMaskEdit>(plan.expected);
        SpectralFileSource source(plan.replacement,true,cancel);
        if(unsigned(source.sampleRate())!=owner.sourceRate || source.frames()!=owner.sourceFrames || source.fingerprint()!=owner.fingerprint)
            throw std::runtime_error("Replacement spectral source content differs");
    }
    else if(r.target==ResourceTarget::CompTake){const auto &owner=std::get<CompTake>(plan.expected);const auto info=SampleAsset::inspect(plan.replacement);if(info.sampleRate!=owner.rate || owner.firstFrame>info.frames || owner.frames>info.frames-owner.firstFrame)throw std::runtime_error("Replacement comp source range differs");}
    else if(r.target==ResourceTarget::DrumSample){drumSampleFrames(plan.replacement);}
    else if(r.target==ResourceTarget::Instrument && r.kind=="sampler"){
        const auto &owner=std::get<Channel>(plan.expected);SamplerInstrument sample(plan.replacement,48000,owner.sampler);
    }else if(r.target==ResourceTarget::Instrument && r.kind=="sf2"){
        const auto &owner=std::get<Channel>(plan.expected);Sf2Instrument soundfont(plan.replacement,48000,owner.bank,owner.preset);
    }else if(pluginKind(r.kind)){
        if(workerExecutable.empty())throw std::runtime_error("Isolated plugin validator is unavailable");
        if(lower(pathToUtf8(plan.replacement.extension()))!="."+r.kind)throw std::runtime_error("Replacement plugin format differs");
        const auto instrument=r.target==ResourceTarget::Instrument;
        const auto index=instrument?std::get<Channel>(plan.expected).preset:std::get<PluginSlot>(plan.expected).index;
        const auto &state=instrument?std::get<Channel>(plan.expected).pluginState:std::get<PluginSlot>(plan.expected).state;
        auto plugin=makeRemotePlugin(workerExecutable,plan.replacement,48000,index,state);
        if(instrument){const auto &owner=std::get<Channel>(plan.expected);const auto ports=plugin->outputBusInfo();
            if(!owner.pluginOutputIds.empty() && owner.pluginOutputIds.size()!=owner.pluginOutputRoutes.size())throw std::runtime_error("Replacement output layout differs");
            if(!owner.vst3OutputIdentities.empty()){
                for(std::size_t i=0;i<owner.vst3OutputIdentities.size();++i){
                    const auto &saved=owner.vst3OutputIdentities[i];
                    if(owner.pluginOutputRoutes[i]>=0 &&
                       std::count_if(ports.begin(),ports.end(),[&](const auto &port){
                           return port.name==saved.name && port.channels==saved.channels && port.main==saved.main;
                       })!=1)throw std::runtime_error("Replacement lacks a unique saved VST3 output");
                }
            }else if(owner.pluginOutputIds.empty()){if(!owner.pluginOutputRoutes.empty() && ports.size()!=owner.pluginOutputRoutes.size())throw std::runtime_error("Replacement output layout differs");}
            else for(std::size_t i=0;i<owner.pluginOutputIds.size();++i)if(owner.pluginOutputRoutes[i]>=0 && std::none_of(ports.begin(),ports.end(),[&](const auto &port){return port.stableId && port.id==owner.pluginOutputIds[i];}))throw std::runtime_error("Replacement lacks a saved output port");
        }
    }else throw std::runtime_error("Unsupported resource type");
    checkCancel(cancel);
}
void applyResourceRelinks(Document &d,const std::vector<ResourceRelinkPlan> &plans){
    if(plans.empty() || plans.size()>1024)throw std::invalid_argument("Invalid resource relocation batch");
    std::unordered_set<std::string> owners;
    for(const auto &plan:plans){
        auto identity=plan.resource.ownerId;
        if(plan.resource.target==ResourceTarget::DrumSample){
            identity.push_back('\0');identity+=plan.resource.reference;
        }
        if(!owners.insert(identity).second || !plan.replacement.is_absolute())throw std::invalid_argument("Duplicate owner or invalid replacement path");
        if(plan.resource.target==ResourceTarget::Instrument || plan.resource.target==ResourceTarget::DrumSample){
            const auto *owner=channelFor(d,plan.resource.ownerId);
            if(!owner || !sameOwner(*owner,std::get<Channel>(plan.expected)))throw std::runtime_error("Resource owner changed; validate again");
        }
        else if(plan.resource.target==ResourceTarget::CompTake){const auto *owner=compTakeFor(d,plan.resource.ownerId);if(!owner || *owner!=std::get<CompTake>(plan.expected))throw std::runtime_error("Resource owner changed; validate again");}
        else if(plan.resource.target==ResourceTarget::SpectralMask){const auto *owner=maskFor(d,plan.resource.ownerId);if(!owner || *owner!=std::get<SpectralMaskEdit>(plan.expected))throw std::runtime_error("Resource owner changed; validate again");}
        else {const auto *owner=effectFor(d,plan.resource.ownerId);if(!owner || !sameOwner(*owner,std::get<PluginSlot>(plan.expected)))throw std::runtime_error("Resource owner changed; validate again");}
    }
    auto next=d;
    for(const auto &plan:plans)if(plan.resource.target==ResourceTarget::Instrument){for(auto &owner:next.channels)if(owner.id==plan.resource.ownerId)owner.asset=pathToUtf8(plan.replacement);}
    else if(plan.resource.target==ResourceTarget::DrumSample){
        for(auto &owner:next.channels)if(owner.id==plan.resource.ownerId){
            forEachDrumAsset(owner.pluginState,[&](std::string &asset){
                if(asset==plan.resource.reference)asset=pathToUtf8(plan.replacement);
            });
        }
    }
        else if(plan.resource.target==ResourceTarget::CompTake){for(auto &comp:next.audioComps)for(auto &take:comp.takes)if(take.id==plan.resource.ownerId)take.asset=pathToUtf8(plan.replacement);}
        else if(plan.resource.target==ResourceTarget::SpectralMask){for(auto &mask:next.spectralMasks)if(mask.id==plan.resource.ownerId)mask.asset=pathToUtf8(plan.replacement);}
        else for(auto &bus:next.mixer)for(auto &owner:bus.effects)if(owner.id==plan.resource.ownerId)owner.asset=pathToUtf8(plan.replacement);
    validate(next);d=std::move(next);
}
}
