// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/DrumKitFile.h"
#include "project/BundledAssets.h"
#include "project/ProjectIO.h"
#include "instruments/drumpads/DrumPadInstrument.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <map>

namespace cw {
namespace {
namespace fs=std::filesystem;
bool sameAudio(const fs::path &a,const fs::path &b) {
    if(!fs::is_regular_file(b) || fs::file_size(a)!=fs::file_size(b))return false;
    if(fs::equivalent(a,b))return true;
    std::ifstream left(a,std::ios::binary),right(b,std::ios::binary);
    std::array<char,16384> x{},y{};
    while(left && right){
        left.read(x.data(),x.size());right.read(y.data(),y.size());
        if(left.gcount()!=right.gcount() || !std::equal(x.begin(),x.begin()+left.gcount(),y.begin()))return false;
    }
    return left.eof() && right.eof();
}
bool bundled(const fs::path &relative) {
    if(!isLibraryPath(relative) || *relative.begin()!="resources")return false;
    auto part=relative.begin();
    return ++part!=relative.end() && *part=="samples";
}
std::string relativeText(const fs::path &path) {
    const auto u=path.generic_u8string();
    return std::string(reinterpret_cast<const char *>(u.data()),u.size());
}
void checkSample(const fs::path &path,std::size_t &budget) {
    if(assetKind(path)!="sampler" || !fs::is_regular_file(path))
        throw std::runtime_error("Missing drum sample: "+pathToUtf8(path.filename()));
    const auto frames=drumSampleFrames(path);
    if(frames>budget)throw std::runtime_error("Drum kit exceeds the sample memory limit.");
    budget-=frames;
}
}
void saveDrumKit(DrumKit kit,const fs::path &target,const fs::path &base,bool portable) {
    validateDrumKit(kit);
    const auto path=fs::absolute(target).lexically_normal();
    auto dir=path.parent_path()/path.stem();
    dir+=".samples";
    std::size_t budget=24*1024*1024;
    std::map<fs::path,std::string> saved;
    std::vector<fs::path> created;
    bool madeFolder=false;
    try {
        for(auto &pad:kit.pads)for(auto &layer:pad.layers){
            if(layer.asset.empty())continue;
            makeBundledAssetRelative(layer.asset,base);
            const auto ref=pathFromUtf8(layer.asset);
            const auto source=fs::absolute(base/ref).lexically_normal();
            if(auto it=saved.find(source);it!=saved.end()){layer.asset=it->second;continue;}
            checkSample(source,budget);
            if(fs::exists(path) && fs::equivalent(source,path))throw std::runtime_error("Choose a different kit file.");
            if(bundled(ref))layer.asset=relativeText(ref);
            else if(!portable)layer.asset=pathToUtf8(source);
            else {
                if(!fs::exists(dir))madeFolder=fs::create_directory(dir);
                if(!fs::is_directory(dir) || fs::is_symlink(dir))throw std::runtime_error("Invalid drum kit sample folder.");
                auto dest=dir/source.filename();
                for(int index=2;fs::exists(dest) && !sameAudio(source,dest);++index){
                    if(index>1024)throw std::runtime_error("Too many conflicting drum sample names.");
                    dest=dir/source.stem();
                    dest+="-"+std::to_string(index);
                    dest+=source.extension();
                }
                if(!fs::exists(dest)){
                    if(!fs::copy_file(source,dest))throw std::runtime_error("Couldn't copy drum sample.");
                    created.push_back(dest);
                }
                layer.asset=relativeText(dest.lexically_relative(path.parent_path()));
            }
            saved.emplace(source,layer.asset);
        }
        savePresetData({{"format","Centweave preset"},{"target","drum-kit"},{"version",1},
                        {"project",nlohmann::json::parse(writeDrumKit(kit))}},path);
    } catch(...) {
        std::error_code ec;
        for(const auto &file:created)fs::remove(file,ec);
        if(madeFolder)fs::remove(dir,ec);
        throw;
    }
}
DrumKit loadDrumKit(const fs::path &path,const fs::path &base) {
    if(fs::file_size(path)>2*1024*1024+1024)throw std::runtime_error("Drum kit is too large");
    const auto data=loadPresetData(path);
    if(data.at("target")!="drum-kit")throw std::runtime_error("Invalid drum kit");
    auto kit=readDrumKit(data.at("project").dump());
    std::size_t budget=24*1024*1024;
    std::map<fs::path,std::string> checked;
    for(auto &pad:kit.pads)for(auto &layer:pad.layers){
        if(layer.asset.empty())continue;
        auto reference=pathFromUtf8(layer.asset);
        const bool factory=bundled(reference);
        if(reference.is_relative()){
            if(reference.has_root_path())throw std::runtime_error("Invalid drum sample path.");
            for(const auto &part:reference)if(part=="..")throw std::runtime_error("Invalid drum sample path.");
            reference=(factory?base:path.parent_path())/reference;
        }
        const auto source=fs::absolute(reference).lexically_normal();
        auto [it,fresh]=checked.try_emplace(source);
        if(fresh){
            checkSample(source,budget);
            it->second=storeLibraryPath(source,base);
        }
        layer.asset=it->second;
    }
    return kit;
}
}
