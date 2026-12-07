// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "platform/windows/WindowOwner.h"
#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>
namespace cw {
namespace {
struct LocationInfo {
    const char *key;
    const char *label;
    const char *childFolder; // null uses the usual input picker when there is no override.
};
constexpr std::array locationInfo{
    LocationInfo{"root","Data root",""},
    LocationInfo{"projects","Projects",""},
    LocationInfo{"recordings","Recordings","recordings"},
    LocationInfo{"exports","Exports","exports"},
    LocationInfo{"media","Generated media","media"},
    LocationInfo{"recovery","Project recovery",""},
    LocationInfo{"presets","Presets and scales","presets"},
    LocationInfo{"samples","Samples and SoundFonts",nullptr},
    LocationInfo{"plugins","Plugins",nullptr},
    LocationInfo{"pluginCache","Plugin scan cache","plugin-scan-cache"}
};
using Path=std::filesystem::path;
using Json=nlohmann::json;

Path normalizedLocation(const Path &path) {
    if(path.empty())return {};
    const auto text=pathToUtf8(path);
    if(text.find('\0')!=std::string::npos || (!path.is_absolute() && (path.has_root_name() || path.has_root_directory())))
        throw std::runtime_error("Enter an absolute path or a path relative to the data root.");
    auto result=path.lexically_normal().make_preferred();
    if(!result.has_filename() && result!=result.root_path())result=result.parent_path();
    return result;
}

bool sameLocation(const Path &a,const Path &b) {
    if(a==b)return true;
    if(a.empty() || b.empty())return false;
#ifdef _WIN32
    if(CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL)return true;
#endif
    std::error_code error;
    return std::filesystem::equivalent(a,b,error) && !error;
}

void rememberLocation(std::vector<Path> &previous,const Path &oldPath,const Path &newPath) {
    std::erase_if(previous,[&](const Path &path){return sameLocation(path,newPath);});
    if(sameLocation(oldPath,newPath))return;
    std::erase_if(previous,[&](const Path &path){return sameLocation(path,oldPath);});
    if(!oldPath.empty())previous.insert(previous.begin(),oldPath);
}

void replaceStorageSettings(const Path &directory,const Json &settings) {
    const auto path=directory/"storage-paths.json";
    const auto temporary=directory/("storage-paths-"+newId()+".tmp");
    try {
        std::ofstream out(temporary,std::ios::binary);
        out<<settings.dump(2)<<'\n';
        out.close();
        if(!out)throw std::runtime_error("Could not save file locations.");
#ifdef _WIN32
        if(!MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Could not save file locations.");
#else
        std::filesystem::rename(temporary,path);
#endif
    }catch(...){
        std::error_code error;
        std::filesystem::remove(temporary,error);
        throw;
    }
}
}

std::filesystem::path AppShell::resolveStorageDirectory(StorageLocation location,const StoragePathSet &paths) const {
    static_assert(locationInfo.size()==std::size_t(StorageLocation::Count));
    const auto &rootOverride=paths[std::size_t(StorageLocation::Root)];
    const auto root=normalizedLocation(std::filesystem::absolute(user_)/rootOverride);
    if(location==StorageLocation::Root)return root;
    const auto index=std::size_t(location);
    if(!paths[index].empty())return normalizedLocation(root/paths[index]);
    const auto folder=locationInfo[index].childFolder;
    return folder ? normalizedLocation(root/folder) : Path{};
}

std::filesystem::path AppShell::storageDirectory(StorageLocation location) const {
    return resolveStorageDirectory(location,storagePaths_);
}

std::filesystem::path AppShell::defaultDialogDirectory(FileDialogKind kind) const {
    switch(kind) {
    case FileDialogKind::ProjectOpen:
    case FileDialogKind::ProjectSave:return storageDirectory(StorageLocation::Projects);
    case FileDialogKind::ExportFile:
    case FileDialogKind::ExportWav:
    case FileDialogKind::ExportFlac:
    case FileDialogKind::ExportOgg:
    case FileDialogKind::ExportMp3:
    case FileDialogKind::ExportM4a:
    case FileDialogKind::ExportMidi:
    case FileDialogKind::ExportScoreVideo:
    case FileDialogKind::SysExSave:return storageDirectory(StorageLocation::Exports);
    case FileDialogKind::OpenScoreBackdrop:
    case FileDialogKind::OpenScoreMidi:return storageDirectory(StorageLocation::Projects);
    case FileDialogKind::SpectralWav:return storageDirectory(StorageLocation::Media);
    case FileDialogKind::AudioFile:
    case FileDialogKind::AudioClip:
    case FileDialogKind::InstrumentFile:return storageDirectory(StorageLocation::Samples);
    case FileDialogKind::PluginFile:return storageDirectory(StorageLocation::Plugins);
    case FileDialogKind::RasterToneBank:
    case FileDialogKind::RasterSfx:
    case FileDialogKind::ScaleFile:
    case FileDialogKind::KeyboardMappingFile:
    case FileDialogKind::ScaleExport:
    case FileDialogKind::KeyboardMappingExport:
    case FileDialogKind::AdditivePresetOpen:
    case FileDialogKind::AdditivePresetSave:
    case FileDialogKind::InstrumentKeyLabelsOpen:
    case FileDialogKind::InstrumentKeyLabelsSave:
    case FileDialogKind::PresetOpen:
    case FileDialogKind::PresetSave:
    case FileDialogKind::CustomScaleOpen:
    case FileDialogKind::CustomScaleSave:return storageDirectory(StorageLocation::Presets);
    case FileDialogKind::WorkspaceExtension:
    case FileDialogKind::Folder:return {};
    }
    return {};
}

void AppShell::loadStoragePaths() {
    try {
        std::ifstream input(user_/"storage-paths.json",std::ios::binary);
        if(!input)return;
        const auto settings=Json::parse(input);
        if(settings.at("version")!=1 || !settings.at("directories").is_object())
            throw std::runtime_error("Unsupported file location settings.");
        StoragePathSet paths;
        for(std::size_t i=0;i<paths.size();++i){
            const auto found=settings["directories"].find(locationInfo[i].key);
            if(found!=settings["directories"].end())paths[i]=normalizedLocation(pathFromUtf8(found->get<std::string>()));
        }
        const auto history=[&](const char *key) {
            std::vector<Path> directories;
            for(const auto &entry:settings.value(key,Json::array())){
                auto path=normalizedLocation(pathFromUtf8(entry.get<std::string>()));
                if(path.is_absolute() && std::ranges::none_of(directories,[&](const auto &other){return sameLocation(other,path);}))
                    directories.push_back(std::move(path));
            }
            return directories;
        };
        auto recordings=history("previousRecordings");
        auto recovery=history("previousRecovery");
        storagePaths_=std::move(paths);
        previousRecordingDirectories_=std::move(recordings);
        previousRecoveryDirectories_=std::move(recovery);
    }catch(const std::exception &){
        status_=L("Could not load file locations. Defaults are in use.");
    }
}

bool AppShell::storageSettingsBusy() const noexcept {
    return recordingOwnsTimeline() || recordingRecoveryFuture_.valid() || pluginImportTask_.valid() ||
           exportFuture_.valid() || compFuture_.valid() || spectralRenderFuture_.valid();
}

void AppShell::applyStoragePaths(const StoragePathSet &draft) {
    StoragePathSet paths;
    std::ranges::transform(draft,paths.begin(),normalizedLocation);
    if(paths==storagePaths_)return;
    if(storageSettingsBusy())throw std::runtime_error("Wait for recording, scanning or export to finish before changing file locations.");

    StoragePathSet resolved;
    for(std::size_t i=0;i<paths.size();++i){
        const auto location=StorageLocation(i);
        auto &path=resolved[i];
        path=resolveStorageDirectory(location,paths);
        if(path.empty() || sameLocation(path,storageDirectory(location)))continue;
        std::error_code error;
        if(locationInfo[i].childFolder)std::filesystem::create_directories(path,error);
        if(error || !std::filesystem::is_directory(path,error))
            throw std::runtime_error(std::string(L("Folder unavailable:"))+" "+pathToUtf8(path));
    }

    auto recordings=previousRecordingDirectories_,recovery=previousRecoveryDirectories_;
    rememberLocation(recordings,storageDirectory(StorageLocation::Recordings),resolved[std::size_t(StorageLocation::Recordings)]);
    rememberLocation(recovery,storageDirectory(StorageLocation::Recovery),resolved[std::size_t(StorageLocation::Recovery)]);
    Json directories=Json::object();
    for(std::size_t i=0;i<paths.size();++i)
        if(!paths[i].empty())directories[locationInfo[i].key]=pathToUtf8(paths[i]);
    const auto encode=[](const std::vector<Path> &paths){
        Json result=Json::array();
        for(const auto &path:paths)result.push_back(pathToUtf8(path));
        return result;
    };
    const auto &projects=resolved[std::size_t(StorageLocation::Projects)];
    auto untitledPath=projectPath_;
    if(!savedDocument_ && !sameLocation(projects,storageDirectory(StorageLocation::Projects)))
        untitledPath=pathToUtf8(projects/"Untitled.cwv");
    replaceStorageSettings(user_,{{"version",1},{"directories",std::move(directories)},
                                  {"previousRecordings",encode(recordings)},{"previousRecovery",encode(recovery)}});
    storagePaths_=std::move(paths);
    previousRecordingDirectories_=std::move(recordings);
    previousRecoveryDirectories_=std::move(recovery);
    projectPath_=std::move(untitledPath);
}

void AppShell::resetStorageSettingsDraft() {
    std::ranges::transform(storagePaths_,storagePathDraft_.begin(),pathToUtf8);
    storagePathError_.clear();
}

void AppShell::drawStorageSettings(Form &form) {
    const auto &t=g().theme();
    form.wrapped(L("Leave a location blank to use its default. Changing a location applies to new files and leaves existing files in place."),t.textDim);
    StoragePathSet draft;
    try{
        std::ranges::transform(storagePathDraft_,draft.begin(),[](const std::string &path){
            return normalizedLocation(pathFromUtf8(path));
        });
    }catch(const std::exception &){
        draft=storagePaths_; // Keep displaying editable text during an incomplete edit.
    }
    const auto labelWidth=std::min(154.f,form.width()*.39f);
    for(std::size_t i=0;i<locationInfo.size();++i){
        const auto location=StorageLocation(i);
        const auto &info=locationInfo[i];
        const auto label=L(info.label);
        const gui::Gui::Scope scope(g(),info.key);
        const auto labelHeight=g().wrappedHeight(std::max(1.f,labelWidth-8),label);
        const auto row=form.row(std::max(24.f,labelHeight));
        g().textWrapped(row.takeLeft(labelWidth-8),label,t.text);
        gui::Row controls(row.cutLeft(labelWidth).takeTop(24),4);
        const auto reset=controls.fromRight(24);
        const auto choose=controls.fromRight(24);
        auto inherited=draft;
        inherited[i].clear();
        const auto defaultPath=resolveStorageDirectory(location,inherited);
        const auto placeholder=defaultPath.empty()?std::string(L("Usual browser or picker location")):pathToUtf8(defaultPath);
        g().textField("path",controls.rest(),storagePathDraft_[i],placeholder);
        if(g().iconButton("choose",gui::Icon::FolderOpen,choose,false,L("Choose folder"))){
            auto initial=resolveStorageDirectory(location,draft);
            if(initial.empty() && location==StorageLocation::Samples)initial=browserDirectory_;
            requestFile(FileDialogKind::Folder,[this,i](const Path &path){storagePathDraft_[i]=pathToUtf8(path);},initial);
        }
        if(g().iconButton("reset",gui::Icon::Recovery,reset,false,L("Use default location"),!storagePathDraft_[i].empty()))
            storagePathDraft_[i].clear();
    }
    form.spacing(4);
    const bool busy=storageSettingsBusy();
    if(busy)form.wrapped(L("Wait for recording, scanning or export to finish before changing file locations."),t.textDim);
    if(!storagePathError_.empty())form.wrapped(storagePathError_,t.red);
    const bool hasChanges=!std::ranges::equal(storagePaths_,storagePathDraft_,{},pathToUtf8);
    form.pushDisabled(busy || !hasChanges);
    if(form.button(L("Apply"),gui::ButtonStyle::Accent)){
        try{
            std::ranges::transform(storagePathDraft_,draft.begin(),[](const std::string &path){return pathFromUtf8(path);});
            applyStoragePaths(draft);
            resetStorageSettingsDraft();
            status_=L("File locations saved.");
        }catch(const std::exception &e){storagePathError_=L(e.what());}
    }
    form.popDisabled();
    form.sameLine();
    if(form.button(L("Restore all defaults")))storagePathDraft_.fill({});
}
} // namespace cw
