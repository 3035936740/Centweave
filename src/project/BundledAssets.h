// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/AssetLibrary.h"
#include "core/DrumKit.h"
#include "core/Model.h"
#include "core/Paths.h"
#include <algorithm>

namespace cw {
// Browser preferences and projects share the same installation-relative roots.
// Keep paths outside these trees intact, even when a filename matches a preset.
inline bool isLibraryPath(const std::filesystem::path &relative) {
    if(relative.empty() || relative.has_root_path())return false;
    for(const auto &part:relative)if(part==".." || part==".")return false;
    auto it=relative.begin();
    if(*it=="example")return true;
    if(*it!="resources")return false;
    return ++it==relative.end() || *it=="samples" || *it=="soundfonts" || *it=="preset-plugins";
}
inline std::string storeLibraryPath(const std::filesystem::path &path, const std::filesystem::path &base) {
    if(base.empty() || !path.is_absolute())return pathToUtf8(path);
    const auto relative=path.lexically_normal().lexically_relative(std::filesystem::absolute(base).lexically_normal());
    if(!isLibraryPath(relative))return pathToUtf8(path);
    const auto text=relative.generic_u8string();
    return {reinterpret_cast<const char *>(text.data()),text.size()};
}
inline std::filesystem::path resolveLibraryPath(const std::filesystem::path &path,const std::filesystem::path &base) {
    if(path.is_absolute())return path;
    return isLibraryPath(path)?base/path:std::filesystem::path{};
}

// Project assets and user libraries have different roots. Only recognize the
// shipped subdirectories, never substitute an arbitrary file by basename.
inline bool makeBundledAssetRelative(std::string &asset, const std::filesystem::path &base,
                                     bool repairMissing=false) {
    namespace fs=std::filesystem;
    if(asset.empty() || base.empty())return false;
    auto path=pathFromUtf8(asset);
    if(!path.is_absolute())return false;
    path=path.lexically_normal();
    // This includes new sample packs, nested folders, and VST3 bundle binaries.
    const auto local=path.lexically_relative(fs::absolute(base).lexically_normal());
    if(isLibraryPath(local) && *local.begin()=="resources") {
        const auto text=local.generic_u8string();
        asset.assign(reinterpret_cast<const char *>(text.data()),text.size());
        return true;
    }
    // VST3 import accepts both a bundle and its binary. Retain the exact
    // selected path so saved plugin state still refers to the same module.
    auto owner=path;
    const auto moduleDir=path.parent_path();
    if(moduleDir.parent_path().filename()=="Contents" &&
       (moduleDir.filename()=="x86_64-win" || moduleDir.filename()=="x86_64-linux")) {
        const auto bundle=moduleDir.parent_path().parent_path();
        if(bundle.extension()==".vst3" && path.stem()==bundle.stem() &&
           (path.extension()==".vst3" || path.extension()==".so"))owner=bundle;
    }
    const auto dir=owner.parent_path();
    const auto name=owner.filename();
    const bool bank=dir.filename()=="soundfonts" && dir.parent_path().filename()=="resources" && assetKind(path)=="sf2";
    const bool sample=dir.parent_path().filename()=="samples" &&
        dir.parent_path().parent_path().filename()=="resources" && path.extension()==".wav";
    const bool plugin=dir.parent_path().filename()=="preset-plugins" &&
        dir.parent_path().parent_path().filename()=="resources" &&
        (dir.filename()=="windows-x64" || dir.filename()=="linux-x64");
    if(!bank && !plugin && !sample)return false;
    const auto root=bank?dir.parent_path():dir.parent_path().parent_path();
    const auto relative=path.lexically_relative(root.parent_path());
    std::error_code error;
    if(root.parent_path()!=fs::absolute(base).lexically_normal() && !fs::equivalent(root,base/"resources",error)) {
        // Samples have common names such as Kick1.wav. Never relink a lost user
        // recording to a factory sound just because the file names match.
        if(sample || !repairMissing || fs::exists(path,error) || error)return false;
        // Legacy projects could contain an old installation's absolute path.
        if(bank && name!="FM-Electric-Piano.sf2" && name!="MuseScore_General.sf2" &&
           name!="UprightPianoKW-small.sf2" && name!="Release_Cut_VCSL.sf2")return false;
        if(plugin && name!="ChiptuneSynth.clap" && name!="PlainOldSynth.clap" &&
           name!="Oiko Wow.clap" && name!="Oiko Weft.vst3")return false;
        if(!fs::exists(base/relative,error))return false;
    }
    asset=pathToUtf8(relative);
#ifdef _WIN32
    std::replace(asset.begin(),asset.end(),'\\','/');
#endif
    return true;
}

inline void normalizeBundledAssets(Document &doc,const std::filesystem::path &base,bool repairMissing=false) {
    for(auto &channel:doc.channels){
        makeBundledAssetRelative(channel.asset,base,repairMissing);
        if(channel.kind=="drumpad")forEachDrumAsset(channel.pluginState,[&](std::string &asset){
            makeBundledAssetRelative(asset,base,repairMissing);
        });
    }
    for(auto &pattern:doc.patterns)for(auto &state:pattern.pluginInputStates)
        makeBundledAssetRelative(state.sourceAsset,base,repairMissing);
    for(auto &comp:doc.audioComps)for(auto &take:comp.takes)
        makeBundledAssetRelative(take.asset,base,repairMissing);
    for(auto &mask:doc.spectralMasks)makeBundledAssetRelative(mask.asset,base,repairMissing);
    for(auto &strip:doc.mixer)for(auto &effect:strip.effects)
        makeBundledAssetRelative(effect.asset,base,repairMissing);
}
}
