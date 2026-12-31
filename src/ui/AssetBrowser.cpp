// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/FileDialogs.h"
#include "platform/windows/WindowOwner.h"
#include "project/ResourceRelink.h"
#include "project/BundledAssets.h"
#include "ui/AppShell.h"
#include "ui/ExampleProjects.h"
#include "ui/FactoryPlugins.h"
#include <set>
#include "gui/Font.h"
#include "engine/PatternSourceSlot.h"
#include "core/ArrangementRows.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>
namespace cw {
namespace {
#ifdef _WIN32
constexpr const char *browserTrashAction="Move to Recycle Bin...";
constexpr const char *browserTrashTitle="Move asset to Recycle Bin?";
constexpr const char *browserTrashConfirm="Move to Recycle Bin";
#else
constexpr const char *browserTrashAction="Move to Trash...";
constexpr const char *browserTrashTitle="Move asset to Trash?";
constexpr const char *browserTrashConfirm="Move to Trash";
#endif

std::filesystem::path browserPath(const std::filesystem::path &path){
    auto result=std::filesystem::absolute(path).lexically_normal().make_preferred();
    if(!result.has_filename() && result!=result.root_path())result=result.parent_path();
    return result;
}
bool sameBrowserPath(const std::filesystem::path &a,const std::filesystem::path &b){
#ifdef _WIN32
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
#else
    return a==b;
#endif
}
bool browserPathContains(const std::filesystem::path &parent,const std::filesystem::path &child){
    auto part=child.begin();
    for(const auto &directory:parent) {
        if(part==child.end() || !sameBrowserPath(directory,*part))return false;
        ++part;
    }
    return !parent.empty();
}
std::string foldBrowserText(std::string value){
    std::ranges::transform(value,value.begin(),[](unsigned char ch){return char(std::tolower(ch));});
    return value;
}
std::string trimmedBrowserTag(std::string value){
    const auto first=value.find_first_not_of(" \t\r\n");
    if(first==std::string::npos)return {};
    value=value.substr(first,value.find_last_not_of(" \t\r\n")-first+1);
    if(std::ranges::any_of(value,[](unsigned char ch){return ch<32 || ch==127;}))return {};
    return value;
}
}
void AppShell::loadBrowserPreferences(){
    std::ifstream input(user_/"asset-browser.txt",std::ios::binary);
    if(!input)return;
    std::string version;
    int limit=0;
    if(!(input>>version>>limit) || (version!="CWAB1" && version!="CWAB2"))return;
    editHistoryLimit_=std::clamp(limit,0,maxEditHistoryLimit_);
    history_.setActionLimit(std::size_t(editHistoryLimit_));
    for(std::string line;std::getline(input,line);){
        std::istringstream record(line);
        char type;
        std::string encoded;
        if(!(record>>type>>std::quoted(encoded)))continue;
        try{
            if(version=="CWAB2" && type=='T'){
                auto name=trimmedBrowserTag(std::move(encoded));
                if(name.empty())continue;
                const auto key=foldBrowserText(name);
                if(std::ranges::none_of(browserTags_,[&](const auto &tag){return foldBrowserText(tag.name)==key;}))
                    browserTags_.push_back({std::move(name),{}});
                continue;
            }
            if(version=="CWAB2" && type=='A'){
                const auto tag=std::ranges::find(browserTags_,encoded,&BrowserTag::name);
                if(tag==browserTags_.end() || !(record>>std::quoted(encoded)))continue;
                const auto path=resolveLibraryPath(pathFromUtf8(encoded),base_);
                if(!path.is_absolute())continue;
                auto normalized=browserPath(path);
                if(std::ranges::none_of(tag->assets,[&](const auto &asset){return sameBrowserPath(asset,normalized);}))
                    tag->assets.push_back(std::move(normalized));
                continue;
            }
            if(type!='D' && type!='F')continue;
            const auto path=resolveLibraryPath(pathFromUtf8(encoded),base_);
            if(!path.is_absolute() || (type=='F' && assetKind(path).empty() && !isMidiFile(path) && !factoryPluginAt(path,base_)))continue;
            auto normalized=browserPath(path);
            if(std::ranges::none_of(browserFavorites_,[&](const auto &entry){return sameBrowserPath(entry.path,normalized);}))
                browserFavorites_.push_back({std::move(normalized),type=='D'});
        }catch(const std::filesystem::filesystem_error &){}
    }
}
void AppShell::saveBrowserPreferences(int historyLimit,std::span<const AssetEntry> favorites,
                                      std::span<const BrowserTag> tags) const{
    const auto path=user_/"asset-browser.txt";
    const auto temporary=user_/("asset-browser-"+newId()+".tmp");
    try{
        std::ofstream output(temporary,std::ios::binary);
        output<<"CWAB2 "<<historyLimit<<'\n';
        for(const auto &entry:favorites)
            output<<(entry.directory?'D':'F')<<' '<<std::quoted(storeLibraryPath(entry.path,base_))<<'\n';
        for(const auto &tag:tags){
            output<<"T "<<std::quoted(tag.name)<<'\n';
            for(const auto &asset:tag.assets)
                output<<"A "<<std::quoted(tag.name)<<' '<<std::quoted(storeLibraryPath(asset,base_))<<'\n';
        }
        output.close();
        if(!output)throw std::runtime_error("Asset browser preferences write failed");
#ifdef _WIN32
        if(!MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Asset browser preferences replacement failed");
#else
        std::filesystem::rename(temporary,path);
#endif
    }catch(...){
        std::error_code ignored;
        std::filesystem::remove(temporary,ignored);
        throw;
    }
}
void AppShell::setEditHistoryLimit(int limit){
    limit=std::clamp(limit,0,maxEditHistoryLimit_);
    if(limit==editHistoryLimit_)return;
    saveBrowserPreferences(limit,browserFavorites_,browserTags_);
    editHistoryLimit_=limit;
    history_.setActionLimit(std::size_t(limit));
}
void AppShell::toggleBrowserFavorite(const AssetEntry &entry){
    try{
        auto next=browserFavorites_;
        auto path=browserPath(entry.path);
        const auto match=std::ranges::find_if(next,[&](const auto &saved){return sameBrowserPath(saved.path,path);});
        if(match==next.end())next.push_back({std::move(path),entry.directory});
        else next.erase(match);
        saveBrowserPreferences(editHistoryLimit_,next,browserTags_);
        browserFavorites_=std::move(next);
    }catch(const std::exception &){status_=L("Could not save asset browser preferences.");}
}
void AppShell::startWaveform(std::optional<std::size_t> channel){
    const auto index = channel.value_or(channelIndex_);
    if(index >= document_.channels.size() || waveformFuture_.valid())return;
    const auto path = sf2Path(index);
    waveformJobAsset_ = document_.channels[index].asset;
    waveformCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=waveformCancel_;
    waveformFuture_=std::async(std::launch::async,[path,cancel]{return SampleAsset::waveform(path,256,cancel.get());});
    status_=L("Loading waveform in background...");
}
void AppShell::pollWaveform(){
    if(!waveformFuture_.valid() || waveformFuture_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
    const bool notify=!pluginFailure_ && channelIndex_<document_.channels.size() && document_.channels[channelIndex_].asset==waveformJobAsset_;
    try{auto result=waveformFuture_.get();if(!waveformCancel_->load()){waveform_=std::move(result);waveformAsset_=waveformJobAsset_;if(notify)status_="Decoded sample waveform (peak envelope).";}}
    catch(const std::exception &e){if(!waveformCancel_->load() && notify)status_=e.what();}
}
void AppShell::refreshResourceLibrary() {
    // Scan once on startup/refresh. Keep expansion state across refreshes and
    // discover new sound banks and sample packs without a hard-coded file list.
    std::set<std::string> expanded;
    const auto remember = [&](auto &&self, const BrowserResourceGroup &group) -> void {
        if (group.expanded) expanded.insert(group.folder);
        for (const auto &child : group.children) self(self, child);
    };
    for (const auto &root : browserResources_) remember(remember, root);

    struct Category { const char *folder, *title; };
    constexpr Category categories[]{
        {"Drum-Loops","Drum loops"}, {"One-Shots","One-shots"}, {"Melodic","Melodic loops"},
        {"Guitar-FX","Guitar FX"}, {"Foley","Foley"}
    };
    const auto rank = [&](const std::string &folder) {
        const auto name = pathFromUtf8(folder).filename();
        return std::ranges::find_if(categories, [&](const Category &c) { return name == c.folder; }) - std::begin(categories);
    };
    const auto scan = [&](auto &&self, BrowserResourceGroup &group, std::string_view kind) -> void {
        group.expanded = expanded.contains(group.folder);
        try {
            for (const auto &entry : listAssets(browserPath(base_ / pathFromUtf8(group.folder)))) {
                if (entry.directory) {
                    std::error_code error;
                    if (std::filesystem::is_symlink(entry.path, error) || error) continue;
                    const auto name = pathToUtf8(entry.path.filename());
                    BrowserResourceGroup child{group.folder + "/" + name, name};
                    if (group.folder == "resources/samples") {
                        const auto index = rank(child.folder);
                        if (index < std::ssize(categories)) child.title = categories[index].title;
                    }
                    self(self, child, kind);
                    if (!child.count) continue;
                    group.count += child.count;
                    group.children.push_back(std::move(child));
                } else if (assetKind(entry.path) == kind) {
                    group.entries.push_back(entry);
                    ++group.count;
                }
            }
        } catch (const std::filesystem::filesystem_error &) {
            // An optional pack may be missing or unreadable.
        }
    };
    browserResources_ = {{"resources/preset-plugins","Preset plugins"},
                         {"resources/soundfonts","SoundFonts"}, {"resources/samples","Samples"}};
    auto &plugins = browserResources_[0];
    plugins.expanded = expanded.contains(plugins.folder);
    if (!factoryPluginPlatform.empty()) for (const auto &preset : factoryPlugins) {
        // Favorites use native separators for case-insensitive comparisons on Windows.
        const auto path = browserPath(base_ / factoryPluginDirectory / preset.file);
        std::error_code error;
        if (std::filesystem::exists(path, error)) plugins.entries.push_back({path, false});
    }
    plugins.count = plugins.entries.size();
    scan(scan, browserResources_[1], "sf2");
    auto &samples = browserResources_[2];
    scan(scan, samples, "sampler");
    std::stable_sort(samples.children.begin(), samples.children.end(),
                     [&](const auto &a, const auto &b) { return rank(a.folder) < rank(b.folder); });
}
void AppShell::showResourceLibrary(bool practice) {
    browserVisible_=true;
    browserTab_=BrowserTab::Files;
    browserResourcesOpen_=true;
    browserResourceScroll_=0;
    browserSearch_.clear();
    if (practice) {
        const auto folder = std::filesystem::path(examples::practiceWave).parent_path();
        for (auto &group : browserResources_) {
            group.expanded = group.folder == "resources/samples";
            for (auto &child : group.children) child.expanded = pathFromUtf8(child.folder) == folder;
        }
    }
}
void AppShell::useBrowserPlugin(const std::filesystem::path &file, std::optional<std::size_t> replace,
                                std::optional<std::size_t> bus) {
    const auto *plugin = factoryPluginAt(file, base_);
    if (!plugin) return;
    try {
        if (plugin->effect) {
            const auto target = bus.value_or(std::size_t(mixerSelection_));
            if (document_.mixer.at(target).effects.size() >= 8) {
                status_ = L("This mixer track already has eight effects.");
                return;
            }
            queuePluginImport({file, PluginDestination::Effect, {}, target});
        } else if (replace) {
            queuePluginImport({file, PluginDestination::Replacement, document_.channels.at(*replace).id});
        } else {
            queuePluginImport({file, PluginDestination::Instrument, {}});
        }
    } catch (const std::exception &e) { status_ = L(e.what()); }
}
void AppShell::refreshBrowser() {
    const bool recovering=!browserError_.empty();
    try {
        browserDirectory_=browserPath(browserDirectory_);
        browserPath_=pathToUtf8(browserDirectory_);
        browserEntries_ = listAssets(browserDirectory_);
        browserError_.clear();
        if(!selectedAsset_.empty() && std::ranges::none_of(browserEntries_,[&](const auto &entry){return !entry.directory && sameBrowserPath(entry.path,selectedAsset_);}))selectedAsset_.clear();
        savePreferences();
        if(recovering)status_="Asset folder loaded.";
    } catch (const std::exception &e) {
        browserEntries_.clear();selectedAsset_.clear();browserScroll_[std::size_t(BrowserTab::Files)]=0;browserError_=e.what();
        status_=std::string(L("Cannot open asset folder:"))+" "+browserPath_;
    }
}
void AppShell::openBrowserDirectory(const std::filesystem::path &directory){
    if(assetPreview_ && sameBrowserPath(assetPreview_->file,selectedAsset_))stopAssetPreview();
    browserVisible_=true;
    browserTab_=BrowserTab::Files;
    browserLocalOpen_=true;
    browserDirectory_=directory;
    browserScroll_[std::size_t(BrowserTab::Files)]=0;
    browserSearch_.clear();
    selectedAsset_.clear();
    refreshBrowser();
}
void AppShell::useAsset(const std::filesystem::path &file, std::optional<std::size_t> replace,bool channelOnly) {
    try {
        const auto kind=assetKind(file);
        if (kind.empty() || !std::filesystem::is_regular_file(file))
            throw std::invalid_argument("Select an existing audio or SF2/SF3 file");
        if (kind == "sampler" && !replace && !channelOnly) {
            importAudioClip(file, 0, 0);
            if (!playlistWin_.open) showPlaylist();
            return;
        }
        std::optional<SampleFileInfo> sample;
        if (kind == "sampler") sample = SampleAsset::inspect(file);
        stopAssetPreview();
        if (!replace || *replace >= document_.channels.size()) stop();
        auto before = document_;
        auto next = before;
        const auto index = assignAsset(next, file, replace);
        makeBundledAssetRelative(next.channels[index].asset,base_);
        const auto &channel = next.channels[index];
        const bool hasNotes = std::ranges::any_of(next.patterns, [&](const Pattern &pattern) {
            return std::ranges::any_of(pattern.notes, [&](const Note &note) { return note.channelId == channel.id; });
        });
        const bool placeAudio = replace && sample && !hasNotes && before.channels[index].kind == "sampler";
        if (placeAudio) {
            appendSamplePart(next, index, 0, *sample);
            validate(next);
        }
        invalidateWaveforms(channel.asset);
        document_ = std::move(next);
        channelIndex_ = index;
        selected_.clear();
        sfPath_ = pathToUtf8(sf2Path());
        changed(before);
        if (placeAudio) {
            selectImportedAudio();
            if (!playlistWin_.open) showPlaylist();
        } else {
            status_ = replace ? L("Instrument replaced; notes preserved.") : L("Instruments added.");
        }
    } catch (const std::exception &e) {
        status_ = L(e.what());
    }
}
bool AppShell::assetDropTarget(gui::Rect r, std::optional<std::size_t> replace) {
    std::string payload;
    if (g().dropTarget(r, "factory-instrument", &payload)) {
        useBrowserPlugin(pathFromUtf8(payload), replace);
        return true;
    }
    if (!g().dropTarget(r, "asset", &payload))return false;
    useAsset(pathFromUtf8(payload), replace);
    return true;
}
void AppShell::stopAssetPreview(bool completed) {
    if(!assetPreview_)return;
    auto preview=std::move(assetPreview_);
    if(preview->device && !preview->device->stop()) {
        status_="Audio stop failed; check device connection.";
        return;
    }
    if(status_=="Previewing sample; project notes unchanged.")
        status_=(completed || playing_ || (rollPreview_ && auditioning_))?"Preview finished. Project notes unchanged.":"Stopped. Space plays from the selected position.";
}
void AppShell::pollAssetPreview() {
    auto &engine=assetPreview_->engine;
    engine.mainThreadTick();
    if(engine.takePluginProcessingError()) {
        const auto reason=engine.processingErrorReason();
        stopAssetPreview();
        status_=reason;
    } else if(engine.finished())stopAssetPreview(true);
}
void AppShell::previewAsset(const std::filesystem::path &file) {
    if(audioExportActive())return;
    if (latencyProbe_) {
        status_=L("Finish latency calibration first");
        return;
    }
    try {
        if (!device_ && !headlessAudio_)
            throw std::runtime_error("No audio device. WAV export is available.");
        // Reuse the device when browsing quickly. Its callback must be idle
        // before the old sample and its streaming buffers are replaced.
        if(!assetPreview_)assetPreview_=std::make_unique<AssetPreview>();
        auto &audio=*assetPreview_;
        if(audio.device && !audio.device->stop())
            throw std::runtime_error("Audio stop failed; check device connection.");
        Document preview;
        assignAsset(preview, file, 0);
        preview.masterGain = document_.masterGain;
        // Monitor the original file without loading the project's insert plugins.
        const auto &master=document_.mixer.front();
        auto &monitor=preview.mixer.front();
        monitor.gain=master.gain;
        monitor.pan=master.pan;
        monitor.muted=master.muted;
        preview.channels[0].mixer = 0;
        if(preview.channels[0].kind=="sampler") {
            // Use exactly the import path: full duration, unity note gain and no ADSR.
            preview.clips.clear();
            appendSamplePart(preview,0,0,SampleAsset::inspect(file));
        } else {
            preview.patterns[0].notes.push_back(
                {newId(), Beat(0), Beat(1), Pitch{}, .8, preview.channels[0].id});
            preview.clips[0].length=Beat(2);
        }
        if(!audio.device && !headlessAudio_)
            audio.device=std::make_unique<MiniaudioBackend>(audio.engine,audioSettings_);
        audio.engine.prepare(preview,file,audio.device?audio.device->sampleRate():48000,false);
        audio.engine.setLoop(false);
        audio.file=browserPath(file);
        if(audio.device)audio.device->start();
        status_ = "Previewing sample; project notes unchanged.";
    } catch (const std::exception &e) {
        assetPreview_.reset();
        status_ = e.what();
    }
}

void AppShell::placeBrowserAsset(const std::filesystem::path &path) {
    const auto kind=assetKind(path);
    const auto at=playbackBeat();
    if(kind=="sampler"){
        importAudioClip(path,at,0);
        showPlaylist();
        return;
    }
    if(kind!="sf2")return;
    const auto pattern=activeUserPatternIndex();
    if(document_.patterns[pattern].arrangementOnly)
        throw std::runtime_error("Create a pattern before placing this SoundFont.");
    stop();
    auto before=document_;
    auto next=before;
    const auto row=assignAsset(next,path);
    makeBundledAssetRelative(next.channels[row].asset,base_);
    Clip clip;
    clip.id=newId();
    clip.patternId=next.patterns[pattern].id;
    clip.channelId=next.channels[row].id;
    clip.channelScoped=true;
    clip.row=firstFreeArrangementRow(next);
    clip.start=Beat::fromDouble(at);
    const auto meter=meterAt(next,at);
    clip.length=Beat::fromDouble(meter.numerator*4./meter.denominator);
    next.clips.push_back(std::move(clip));
    validate(next);
    document_=std::move(next);
    channelIndex_=row;
    patternIndex_=pattern;
    rackPatternId_=document_.patterns[pattern].id;
    clipSelection_=document_.clips.back().id;
    selected_.clear();noteSelection_.clear();waveform_.clear();
    sfPath_=pathToUtf8(sf2Path());
    const int visibleRows=std::max(1,int(playlistDropRect_.h/playlistRowHeight_));
    const int arrangementRow=document_.clips.back().row;
    trackOffset_=std::clamp(trackOffset_,float(std::max(0,arrangementRow-visibleRows+1)),float(arrangementRow));
    changed(before);
    showPlaylist();
    status_=L("Current pattern placed on the new SoundFont track.");
}

std::optional<std::string> AppShell::browserRecycleBlock(const AssetEntry &entry) const {
    if(recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid())
        return std::string(L("Finish recording or export before recycling assets."));
    std::error_code error;
    const auto state=std::filesystem::status(entry.path,error);
    if(error || (entry.directory ? !std::filesystem::is_directory(state) : !std::filesystem::is_regular_file(state)))
        return std::string(L("This asset is no longer available."));
    const auto target=std::filesystem::canonical(entry.path,error);
    if(error || target==target.root_path())return std::string(L("This location cannot be recycled."));
    const auto affects=[&](const std::filesystem::path &path) {
        if(path.empty())return false;
        std::error_code ec;
        const auto resolved=std::filesystem::weakly_canonical(path,ec);
        const auto normalized=ec ? browserPath(path) : resolved;
        return sameBrowserPath(target,normalized) || (entry.directory && browserPathContains(target,normalized));
    };
    const auto bundled=std::filesystem::weakly_canonical(base_/"resources",error);
    if((!error && browserPathContains(bundled,target)) || affects(base_) || affects(user_) ||
       affects(pathFromUtf8(projectPath_)))
        return std::string(L("Centweave or the current project uses this location."));
    const auto references=projectResourceReferences(document_,base_);
    if(std::ranges::any_of(references,[&](const auto &reference){return affects(reference.resolved);}))
        return std::string(L("The current project uses this asset or an item inside it."));
    return {};
}

void AppShell::queueBrowserRecycle(const AssetEntry &entry) {
    if(const auto blocked=browserRecycleBlock(entry))status_=*blocked;
    else browserRecycle_=entry;
}

void AppShell::recycleBrowserAsset(const AssetEntry &entry) {
    if(const auto blocked=browserRecycleBlock(entry)){
        status_=*blocked;
        return;
    }
    const auto path=browserPath(entry.path);
    const auto affected=[&](const std::filesystem::path &candidate) {
        return sameBrowserPath(path,candidate) || (entry.directory && browserPathContains(path,candidate));
    };
    if(assetPreview_ && affected(assetPreview_->file))stopAssetPreview();
    moveToRecycleBin(path);
    std::erase_if(browserFavorites_,[&](const auto &asset){return affected(asset.path);});
    for(auto &tag:browserTags_)std::erase_if(tag.assets,affected);
    if(affected(selectedAsset_))selectedAsset_.clear();
    if(affected(browserDirectory_))openBrowserDirectory(path.parent_path());
    else refreshBrowser();
    try {
        saveBrowserPreferences(editHistoryLimit_,browserFavorites_,browserTags_);
        status_=L("Asset moved to the system trash.");
    } catch(const std::exception &) {
        status_=L("Asset moved to the system trash. Browser preferences could not be saved.");
    }
}
// A pending keyboard preload owns the same bank even if a knob moved
// during decoding. Publish the latest tone when taking the receiver.
static bool sameKeyboardBank(const Channel &loaded,const Channel &source){
    if(loaded.id!=source.id || source.kind!="sf2")return false;
    if(loaded.sf2Tone==source.sf2Tone)return sameInstrumentSource(loaded,source);
    auto updated=loaded;
    updated.sf2Tone=source.sf2Tone;
    return sameInstrumentSource(updated,source);
}
bool AppShell::auditionGraphMatches(double rate,std::uint32_t bridge,const std::filesystem::path &worker) const{
    return auditionGraph_ && auditionGraph_->generation==auditionEngine_.playbackGeneration() &&
        auditionEngine_.playbackTimingMatches(rate,bridge) && auditionGraph_->root==base_ && auditionGraph_->worker==worker;
}
std::optional<std::size_t> AppShell::reusableKeyboardChannel(double rate,std::uint32_t bridge,const std::filesystem::path &worker) const{
    if(!auditionGraphMatches(rate,bridge,worker))return {};
    const auto &score=*auditionGraph_->score;
    if(auditionGraph_->range){
        // A native keyboard audition also exposes project state. Keep that
        // path to a single origin without arrangement automation or presets.
        const bool selectable=isBuiltinInstrument(document_.channels[channelIndex_]) ||
            (score.channels.size()==1 && score.automation.empty() && !auditionEngine_.hasPreparedProgramSources());
        if(selectable && !isPatternSourceSlot(auditionEngine_.renderInstrument(channelIndex_)) &&
           AudioEngine::sameStoppedPlaybackGraph(score,document_))return channelIndex_;
        return {};
    }
    const auto &source=document_.channels[channelIndex_];
    if(score.channels.front().id!=source.id || !sameInstrumentSource(score.channels.front(),source))return {};
    if(score.channels.front()==source && score.mixer==document_.mixer && score.masterGain==document_.masterGain)return 0;
    Document preview;
    preview.channels={source};
    preview.mixer=document_.mixer;
    if(AudioEngine::sameStoppedPlaybackGraph(score,preview))return 0;
    return {};
}
void AppShell::prepareKeyboardAudition(std::unique_ptr<IInstrument> preloadedSf2,
                                      std::span<InitialGraphPlugin> sources,std::unique_ptr<IInstrument> midiSeed,
                                      bool deferHeldKey) {
    if (document_.channels.empty()) throw std::runtime_error(L("No instrument track"));
    const auto &source = document_.channels[channelIndex_];
    // The stopped song graph already owns this plugin. Starting its preview
    // stream avoids constructing a third instance just to play one note.
    if (!playing_ && !paused_ && !enginePreviewing_ && !auditioning_ && !rollPreview_ &&
        !projectAudioLoad_ && !addedAudioPending_ && !pluginFailure_ &&
        !inputSession_ && device_ && isPluginKind(source.kind) && preparedDocument_ &&
        // An automatically opened port may first receive a key after the
        // user has closed the editor. Use the selected song track, not a
        // newly constructed one-channel preview with no prepared origin.
        (!midiMonitoring() || (sources.empty() && !midiSeed &&
            (midiMonitor_==MidiMonitor::Automatic || (!auditionGraph_ && document_.channels.size()==1)) &&
            document_.automation.empty() && !engine_.hasPreparedProgramSources())) &&
        ((midiMonitoring() && engine_.pluginInputPrimed(channelIndex_)) || !hasPluginInputHistory(source)) &&
        AudioEngine::sameStoppedPlaybackGraph(*preparedDocument_,document_) &&
        engine_.playbackTimingMatches(device_->sampleRate(),device_->pluginBridgeFrames()) &&
        engine_.sourceMatches(channelIndex_,source) && engine_.instrument(channelIndex_)) {
        engine_.updateMix(document_);
        engine_.setAuditionOnly(true);
        device_->start();
        enginePreviewing_ = true;
    }
    keyboardMain_ = playing_ || (enginePreviewing_ && !paused_);
    keyboardChannel_ = keyboardMain_ ? channelIndex_ : 0;
    if(rollPreview_){
        keyboardChannel_=channelIndex_;
        return;
    }
    if (!keyboardMain_) {
        if(deferHeldKey && !headlessAudio_ && waitingForPreviewDevice()){
            // Only a still-held on-screen key can wait. The main graph
            // above and external MIDI keep their existing event timing.
            previewOpen_.heldChannel=source.id;
            return;
        }
        if (!auditionDevice_ && !headlessAudio_)
            auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
        if(auditioning_ && auditionChannel_==source.id){keyboardChannel_=auditionChannelIndex_;return;}
        const auto rate=auditionDevice_?auditionDevice_->sampleRate():48000;
        const auto bridge=auditionDevice_?auditionDevice_->pluginBridgeFrames():512;
        const auto worker=pluginWorkerExecutable();
        InitialGraphPlugin instrument;
#ifdef _WIN64
        if(deferHeldKey && keyboardRollKey_ && !headlessAudio_ && isPluginKind(source.kind) &&
           !reusableKeyboardChannel(rate,bridge,worker)) {
            // The SDK owner constructs the receiver. While it opens, keep just
            // the latest key and do not interrupt the existing audio graph.
            if(!keyboardSource_ || keyboardSource_->descriptor.id!=source.id ||
               !sameInstrumentSource(keyboardSource_->descriptor,source) || keyboardSource_->root!=base_ ||
               keyboardSource_->worker!=worker || keyboardSource_->rate!=rate || keyboardSource_->bridgeFrames!=bridge)
                keyboardSource_=keyboardStaging_.request(source,base_,rate,false,worker,bridge);
            const auto phase=keyboardSource_->phase.load(std::memory_order_acquire);
            if(phase==PreparedPluginSource::Phase::Pending){
                previewOpen_.heldChannel=source.id;
                if(g_)g().requestRedraw(.01);
                return;
            }
            auto ready=std::move(keyboardSource_);
            if(phase!=PreparedPluginSource::Phase::Ready)
                throw std::runtime_error(ready->error.empty()?"Plugin audition cancelled":ready->error);
            instrument={source.id,ready->claim()};
        }
#endif
        // A project preload leaves pending driver events for the first MIDI tick.
        detachMidiAudio(sources.empty());
        auditioning_=false;
        auditionChannel_.clear();
        if(auditionDevice_ && !auditionDevice_->stop()){
            auditionDevice_.reset();
            auditionGraph_.reset();
            throw std::runtime_error("Audio stop failed; check device connection.");
        }
        if(const auto channel=reusableKeyboardChannel(rate,bridge,worker)){
            resetKeyboardAudio(auditionEngine_,*channel);
            if(auditionGraph_->range)auditionEngine_.updateMix(document_);
            else{
                Document preview;
                preview.channels={source};
                preview.mixer=document_.mixer;
                preview.masterGain=document_.masterGain;
                auditionEngine_.updateMix(preview);
            }
            auditionGraph_->generation=auditionEngine_.playbackGeneration();
            keyboardChannel_=*channel;
        }else{
            // A monitored rack selection may have prepared this exact receiver.
            // Only consume a completed matching job. A stale job belongs to its
            // original preset, root and device rate.
            if(!preloadedSf2 && source.kind=="sf2" && keyboardSf2Load_ && keyboardSf2PendingChannel_.empty()) {
                auto &load=*keyboardSf2Load_;
                if(sameKeyboardBank(load.source,source) &&
                   load.root==base_ && load.rate==rate && load.future.valid() &&
                   load.future.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
                    auto ready=std::move(load.future);
                    keyboardSf2Load_.reset();
                    preloadedSf2=ready.get();
                }
            }
            if(auto *sf=dynamic_cast<Sf2Instrument *>(preloadedSf2.get()))sf->requestTone(source.sf2Tone);
            auditionGraph_.reset();
            Document preview;
            preview.channels = {source};
            preview.mixer = document_.mixer;
            preview.masterGain = document_.masterGain;
            preview.patterns[0].notes.clear();
            auditionEngine_.prepare(preview, base_, rate, false, worker, bridge,
                                    false, directVst3PlaybackProtectionFrames, false, std::move(preloadedSf2), std::move(instrument), sources);
            auditionGraph_=AuditionGraph{std::make_shared<const Document>(std::move(preview)),base_,worker,
                auditionEngine_.playbackGeneration(),false};
        }
        auditionEngine_.setAuditionOnly(true);
        auditionEngine_.setLoop(false);
        const bool plugin=isPluginKind(source.kind);
        // Without MIDI input or retained controls, preview the existing
        // receiver directly. Building a private MIDI session opens more SDK instances.
        if(!plugin || midiMonitoring() || hasPluginInputHistory(source))
            primeMidiControls(auditionEngine_,keyboardChannel_,std::move(midiSeed));
        if(auditionDevice_)auditionDevice_->start();
        auditioning_=true;
        auditionChannel_=source.id;
        auditionChannelIndex_=keyboardChannel_;
    }
}
bool AppShell::keyboardNeedsSf2() const {
    if (latencyProbe_ || playing_ || (enginePreviewing_ && !paused_) || rollPreview_ ||
        channelIndex_ >= document_.channels.size() || (!device_ && !headlessAudio_)) return false;
    const auto &source = document_.channels[channelIndex_];
    if(source.kind!="sf2" || (auditioning_ && auditionChannel_==source.id))return false;
    if(!auditionGraph_ || (!auditionDevice_ && !headlessAudio_))return true;
    const auto rate=auditionDevice_?auditionDevice_->sampleRate():48000;
    const auto bridge=auditionDevice_?auditionDevice_->pluginBridgeFrames():512;
    return !reusableKeyboardChannel(rate,bridge,pluginWorkerExecutable());
}

bool AppShell::keyboardSf2Ready() {
    const auto &source = document_.channels[channelIndex_];
    const auto rate = auditionDevice_ ? auditionDevice_->sampleRate() : device_ ? device_->sampleRate() : 48000.;
    if (keyboardSf2Load_) {
        const auto &load = *keyboardSf2Load_;
        const bool busy = load.future.valid() && load.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
        if (sameKeyboardBank(load.source,source) &&
            load.root == base_ && load.rate == rate && load.future.valid()) return !busy;
        if (busy) return false;
    }
    // Retiring a large SoundFont can itself stall a click. Destroy the
    // completed, superseded result on the loader before creating its successor.
    auto retired=std::move(keyboardSf2Load_);
    keyboardSf2Load_.reset();
    keyboardSf2Load_.emplace(Sf2KeyboardLoad{source, base_, rate,
        std::async(std::launch::async, [source, root = base_, rate, retired=std::move(retired)]() mutable {
            retired.reset();
            return makeBuiltinInstrument(source, root, rate);
        })});
    return false;
}

void AppShell::sendKeyboardNote() {
    std::unique_ptr<IInstrument> preloaded;
    if (!keyboardSf2PendingChannel_.empty()) {
        keyboardSf2PendingChannel_.clear();
        auto load = std::move(*keyboardSf2Load_);
        keyboardSf2Load_.reset();
        preloaded = load.future.get();
    }
    prepareKeyboardAudition(std::move(preloaded),{},{},true);
    if(!previewOpen_.heldChannel.empty())return;
    auto &receiver=keyboardMain_?engine_:auditionEngine_;
    receiver.setRollPreviewHeadroom(keyboardRollKey_ && !playing_ && !rollPreview_ && !inputSession_ &&
                                    isPluginKind(document_.channels[channelIndex_].kind));
    if (!receiver.previewNote(keyboardId_, keyboardChannel_, keyboardHz_, keyboardVelocity_, true))
        throw std::runtime_error("Audition queue is full");
    status_ = "Keyboard audition; release to stop the note.";
}

void AppShell::pollKeyboardSf2() {
#ifdef _WIN64
    if(keyboardSource_ && (previewOpen_.heldChannel.empty() || !keyboardId_ || !keyboardRollKey_ ||
       channelIndex_>=document_.channels.size() || keyboardSource_->descriptor.id!=document_.channels[channelIndex_].id ||
       playing_ || rollPreview_)){
        keyboardStaging_.cancelUnclaimed();
        keyboardSource_.reset();
    }
    keyboardStaging_.pump();
#endif
    if(!rollWin_.open && keyboardSf2PendingChannel_.empty() && previewOpen_.heldChannel.empty())return;
    try {
        if(!previewOpen_.heldChannel.empty()){
            if(!keyboardId_ || channelIndex_>=document_.channels.size() ||
               document_.channels[channelIndex_].id!=previewOpen_.heldChannel || playing_ || rollPreview_){
                keyboardOff();
            }else if(!waitingForPreviewDevice()){
                previewOpen_.heldChannel.clear();
                sendKeyboardNote();
            }
            return;
        }
        const bool needsLoad=keyboardNeedsSf2();
        if(!keyboardSf2PendingChannel_.empty() &&
           (!needsLoad || document_.channels[channelIndex_].id!=keyboardSf2PendingChannel_)){
            keyboardOff();
            return;
        }
        if(!needsLoad)return;
        if (keyboardSf2Ready() && !keyboardSf2PendingChannel_.empty() && !waitingForPreviewDevice())sendKeyboardNote();
    } catch (const std::exception &error) {
        keyboardSf2PendingChannel_.clear();
        keyboardId_ = 0;
        keyboardOff();
        status_ = error.what();
    }
}

void AppShell::keyboardOn(double hz, double velocity, bool rollKey) {
    if(audioExportActive() || latencyProbe_ || (rollPreview_ && !auditioning_))return;
    try {
        // Join consecutive key-strip hits and pitch-link previews. Typing,
        // note editing, MIDI input and timeline playback use independent gates.
        if(rollKey && keyboardId_ && keyboardHz_!=hz && velocity>0. && typingPianoKey_==gui::Key::None &&
           !playing_ && !rollPreview_ && !inputSession_ && !pluginFailure_ &&
           channelIndex_<document_.channels.size() && isPluginKind(document_.channels[channelIndex_].kind) &&
           (keyboardMain_ ? enginePreviewing_ && !paused_ && keyboardChannel_==channelIndex_
                          : auditioning_ && auditionChannel_==document_.channels[channelIndex_].id)){
            const auto *output=keyboardMain_?device_.get():auditionDevice_.get();
            const auto id=AudioEngine::keyboardPreviewBit | previewCounter_++;
            // Leave room for the release tails of keys already crossed.
            // The audio owner also requires back-to-back slides on short blocks.
            const auto load=output && !output->duplex()?output->callbackLoadPercent():0.;
            if(!(keyboardMain_?engine_:auditionEngine_).previewKeyboardSlide(
                   keyboardId_,id,keyboardChannel_,hz,velocity,load))
                throw std::runtime_error("Audition queue is full");
            keyboardId_=id;
            keyboardHz_=hz;
            keyboardVelocity_=velocity;
            return;
        }
        keyboardOff();
        if (velocity <= 0.) return;
        keyboardRollKey_=rollKey;
        if (!device_ && !headlessAudio_)
            throw std::runtime_error("No audio device. WAV export is available.");
        keyboardId_ = AudioEngine::keyboardPreviewBit | previewCounter_++;
        keyboardHz_ = hz;
        keyboardVelocity_ = velocity;
        if (keyboardNeedsSf2()) {
            if (!auditionDevice_ && !headlessAudio_ && !waitingForPreviewDevice())
                auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
            keyboardSf2PendingChannel_ = document_.channels[channelIndex_].id;
            if (!keyboardSf2Ready() || waitingForPreviewDevice()) {
                status_ = L("Loading SoundFont for audition...");
                return;
            }
        }
        sendKeyboardNote();
    } catch (const std::exception &error) {
        keyboardSf2PendingChannel_.clear();
        keyboardId_ = 0;
        keyboardOff();
        status_ = error.what();
    }
}
void AppShell::keyboardOff() {
    linkPreviewId_=0;
    linkPreviewUntil_=0.;
    nextLinkAttack_=0.;
    keyboardRollKey_=false;
    typingPianoKey_ = gui::Key::None;
    if (!keyboardSf2PendingChannel_.empty() || !previewOpen_.heldChannel.empty()) {
        previewOpen_.heldChannel.clear();
        keyboardSf2PendingChannel_.clear();
        keyboardId_ = 0;
        if(status_==L("Loading SoundFont for audition..."))status_="Keyboard key released.";
    }
    if (keyboardId_) {
        (keyboardMain_ ? engine_ : auditionEngine_)
            .previewNote(keyboardId_, keyboardChannel_, 440, .8, false);
        keyboardId_ = 0;
        if(status_=="Keyboard audition; release to stop the note.")status_="Keyboard key released.";
    }
    keyboardHz_ = 0;
    activeKey_ = -1;
}

bool AppShell::typingPianoAvailable() {
    return rollWin_.open && g().isWindowFront("roll") && !g().focusLost() &&
        !g().keyboardCaptured() && !g().modalOpen() && !g().popupOpen();
}

void AppShell::typingPianoKeyboard() {
    using gui::Key;
    if(!typingPianoAvailable())return;
    if(!(g().mods() & gui::ModSuper) && g().key(Key::T, gui::ModCtrl, false)) {
        typingPiano_ = !typingPiano_;
        if(!typingPiano_ && typingPianoKey_ != Key::None)keyboardOff();
        status_ = typingPiano_ ? "Typing keyboard on (Z–M / Q–P)." : "Typing keyboard off.";
    }
    if(!typingPiano_)return;
    if(typingPianoKey_ != Key::None && !g().keyHeld(typingPianoKey_))keyboardOff();
    if(!g().hasKeyInput() || g().down(0) || latencyProbe_ ||
       (g().mods() & (gui::ModCtrl | gui::ModShift | gui::ModAlt | gui::ModSuper)))return;

    constexpr std::array keys{
        Key::Z, Key::S, Key::X, Key::D, Key::C, Key::V, Key::G, Key::B, Key::H, Key::N, Key::J, Key::M,
        Key::Q, Key::Num2, Key::W, Key::Num3, Key::E, Key::R, Key::Num5, Key::T,
        Key::Num6, Key::Y, Key::Num7, Key::U, Key::I, Key::Num9, Key::O, Key::Num0, Key::P
    };
    std::size_t note = keys.size();
    for(std::size_t i = 0; i < keys.size(); ++i)
        if(g().key(keys[i], gui::ModNone, false) && g().keyHeld(keys[i]))note = i;
    if(note == keys.size())return;

    const int midi = 60 + int(note);
    const auto frequency = document_.tuning.keyboardMapping ? mappedKeyHz(document_.tuning, midi) :
        std::optional<double>(standardHz(midi) * document_.referenceHz / 440.0);
    if(!frequency) {
        if(typingPianoKey_ != Key::None)keyboardOff();
        status_ = "Unmapped keyboard key; no sound.";
        return;
    }
    keyboardOn(*frequency);
    if(keyboardId_) {
        typingPianoKey_ = keys[note];
        activeKey_ = int(std::lround(69 + 12 * std::log2(*frequency / document_.referenceHz)));
    }
}

void AppShell::browserContextMenu() {
    using gui::Icon;
    if(!browserContext_)return;
    if(!g().beginPopup("browser-context",{},310,0,gui::Side::Cursor)){
        browserContext_.reset();
        return;
    }
    const auto entry=*browserContext_;
    const auto &path=entry.path;
    const auto parent=path.parent_path();
    const bool hasParent=!parent.empty() && parent!=path;
    std::error_code error;
    const auto state=std::filesystem::status(path,error);
    const auto *plugin=factoryPluginAt(path,base_);
    const bool available=!error && (plugin ? std::filesystem::exists(state) :
        entry.directory ? std::filesystem::is_directory(state) : std::filesystem::is_regular_file(state));
    const auto kind=entry.directory ? std::string{} : assetKind(path);
    const bool canEdit=!recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid();
    const bool canAdd=canEdit && document_.channels.size()<32;
    const bool favorite=std::ranges::any_of(browserFavorites_,[&](const auto &saved){return sameBrowserPath(saved.path,path);});
    enum class Action {None, Preview, Replace, Add, Arrange, Browse, Parent, Reveal, Copy, Favorite,
                      AddTag, RenameTag, ToggleTag, Shell, Recycle};
    Action action=Action::None;
    std::size_t tagIndex=0;
    g().menuLabel(path.has_filename()?pathToUtf8(path.filename()):pathToUtf8(path));
    g().menuSeparator();
    if(entry.directory) {
        if(g().menuItem(L("Browse folder"),{},false,available,Icon::FolderOpen))action=Action::Browse;
    } else if(isMidiFile(path)) {
        if(g().menuItem(L("Import MIDI"), {}, false, canAdd && available, Icon::Midi))beginMidiImport(path, std::nullopt);
    } else if(plugin) {
        if(plugin->effect) {
            if(g().menuItem(L("Add to mixer"),{},false,available && canEdit,Icon::Mixer))action=Action::Add;
        } else {
            if(g().menuItem(L("Add instrument channel"),{},false,available && canAdd,Icon::Plus))action=Action::Add;
            if(g().menuItem(L("Replace channel"),{},false,available && canEdit && channelIndex_<document_.channels.size()))
                action=Action::Replace;
        }
    } else if(!kind.empty()) {
        if(g().menuItem(L("Preview"),{},false,available,Icon::Headphones))action=Action::Preview;
        if(g().menuItem(L("Replace channel"),{},false,available && canEdit && channelIndex_<document_.channels.size()))
            action=Action::Replace;
        if(g().menuItem(L("Add instrument channel"),{},false,available && canAdd,Icon::Plus))action=Action::Add;
        if(g().menuItem(L(kind=="sampler"?"Place audio at cursor":"Place SoundFont pattern at cursor"),
                        {},false,available && canEdit && (kind=="sampler" || canAdd),Icon::Playlist))
            action=Action::Arrange;
    }
    if(g().menuItem(L("Browse containing folder"),{},false,hasParent,Icon::Folder))action=Action::Parent;
    g().menuSeparator();
    if(g().menuItem(L(favorite?"Remove from favorites":"Add to favorites"),{},false,true,Icon::Star))
        action=Action::Favorite;
    if(g().beginMenu(L("Asset tags"),true,255)){
        if(g().menuItem(L("Add tag..."),{},false,true,Icon::Plus))action=Action::AddTag;
        if(g().menuItem(L("Rename tag..."),{},false,!browserTags_.empty(),Icon::Pencil))action=Action::RenameTag;
        if(!browserTags_.empty())g().menuSeparator();
        for(std::size_t i=0;i<browserTags_.size();++i){
            const auto &tag=browserTags_[i];
            const gui::Gui::Scope scope(g(),i);
            const bool assigned=std::ranges::any_of(tag.assets,[&](const auto &asset){return sameBrowserPath(asset,path);});
            if(g().menuItem(tag.name,{},assigned)){
                action=Action::ToggleTag;
                tagIndex=i;
            }
        }
        g().endMenu();
    }
    g().menuSeparator();
    if(g().menuItem(L(entry.directory?"Open in file manager":"Show in file manager"),{},false,available,Icon::FolderOpen))
        action=Action::Reveal;
    if(g().menuItem(L("Copy full path")))action=Action::Copy;
    if(fileContextMenuAvailable() && g().menuItem(L("Windows context menu..."),{},false,available))
        action=Action::Shell;
    if(g().menuItem(L(browserTrashAction),{},false,available && canEdit && hasParent,Icon::Trash))
        action=Action::Recycle;
    g().endPopup();
    if(action==Action::None)return;
    browserContext_.reset();
    try{
        switch(action){
        case Action::Preview:previewAsset(path);break;
        case Action::Replace:
            if(plugin)useBrowserPlugin(path,channelIndex_);else useAsset(path,channelIndex_);
            break;
        case Action::Add:
            if(plugin)useBrowserPlugin(path);else useAsset(path,{},true);
            break;
        case Action::Arrange:placeBrowserAsset(path);break;
        case Action::Browse:openBrowserDirectory(path);break;
        case Action::Parent:
            openBrowserDirectory(parent);
            if(!entry.directory && browserError_.empty() && available)selectedAsset_=path;
            break;
        case Action::Reveal:revealInFileManager(path);break;
        case Action::Copy:g().setClipboard(pathToUtf8(path));break;
        case Action::Favorite:toggleBrowserFavorite(entry);break;
        case Action::AddTag:browserTagDraft_=BrowserTagDraft{path,{},{}};break;
        case Action::RenameTag:{
            const auto tag=std::ranges::find_if(browserTags_,[&](const auto &tag){
                return std::ranges::any_of(tag.assets,[&](const auto &asset){return sameBrowserPath(asset,path);});
            });
            const auto index=tag==browserTags_.end()?0:std::size_t(tag-browserTags_.begin());
            browserTagDraft_=BrowserTagDraft{path,browserTags_[index].name,{},int(index)};
            break;
        }
        case Action::ToggleTag:{
            auto tags=browserTags_;
            auto &assets=tags[tagIndex].assets;
            if(!std::erase_if(assets,[&](const auto &asset){return sameBrowserPath(asset,path);}))
                assets.push_back(browserPath(path));
            saveBrowserPreferences(editHistoryLimit_,browserFavorites_,tags);
            browserTags_=std::move(tags);
            break;
        }
        case Action::Shell:{
            g().cancelPointerCapture();
            const auto result=showFileContextMenu(path);
            if(result==FileContextMenuResult::RecycleRequested)queueBrowserRecycle(entry);
            else if(result==FileContextMenuResult::Invoked)refreshBrowser();
            break;
        }
        case Action::Recycle:queueBrowserRecycle(entry);break;
        case Action::None:break;
        }
    }catch(const std::exception &e){status_=L(e.what());}
    g().requestRedraw();
}

void AppShell::browserDialogs() {
    if(pendingProjectPopup_ || closeApproved_){
        browserTagDraft_.reset();
        browserRecycle_.reset();
        return;
    }
    if(browserTagDraft_){
        auto &draft=*browserTagDraft_;
        const bool rename=draft.index>=0;
        bool open=true,apply=false;
        if(g().beginModal("browser-tag",L(rename?"Rename tag":"Add tag"),470,rename?210:156,&open)){
            Form form(g(),g().windowContent().shrink(12),105);
            if(rename){
                std::vector<std::string> choices;
                choices.reserve(browserTags_.size());
                for(const auto &tag:browserTags_)choices.push_back(tag.name);
                if(form.combo(L("Asset tag"),draft.index,choices)){
                    draft.name=choices[std::size_t(draft.index)];
                    draft.error.clear();
                }
                form.wrapped(L("Renaming updates this tag on every asset."),g().theme().textDim);
            }
            const auto label=L("Tag name");
            if(draft.focusName){g().focus(g().id(label));draft.focusName=false;}
            const bool enter=g().keyDownAny(gui::Key::Enter) && !g().ctrl() && !g().alt();
            const bool committed=form.textField(label,draft.name,{},true);
            if(!draft.error.empty())form.wrapped(draft.error,g().theme().red);
            form.pushDisabled(trimmedBrowserTag(draft.name).empty());
            apply=form.button(L("Apply"),gui::ButtonStyle::Accent) || (enter && committed);
            form.popDisabled();
            form.sameLine();
            if(form.button(L("Cancel")) || g().keyDownAny(gui::Key::Escape))open=false;
        }
        g().endModal();
        if(apply && open){
            try{
                auto tags=browserTags_;
                const auto name=trimmedBrowserTag(draft.name);
                if(name.empty())throw std::runtime_error("Enter a valid tag name.");
                const auto key=foldBrowserText(name);
                const auto existing=std::ranges::find_if(tags,[&](const auto &tag){return foldBrowserText(tag.name)==key;});
                if(rename){
                    const auto selected=tags.begin()+draft.index;
                    if(existing!=tags.end() && existing!=selected)
                        throw std::runtime_error("A tag with this name already exists.");
                    selected->name=name;
                }else{
                    const auto path=browserPath(draft.asset);
                    if(existing==tags.end())tags.push_back({name,{path}});
                    else if(std::ranges::none_of(existing->assets,[&](const auto &asset){return sameBrowserPath(asset,path);}))
                        existing->assets.push_back(path);
                }
                saveBrowserPreferences(editHistoryLimit_,browserFavorites_,tags);
                browserTags_=std::move(tags);
                open=false;
            }catch(const std::exception &e){draft.error=L(e.what());}
        }
        if(!open){browserTagDraft_.reset();g().requestRedraw();}
    }
    if(browserRecycle_){
        bool open=true,confirmed=false;
        if(g().beginModal("browser-recycle",L(browserTrashTitle),495,188,&open)){
            const auto content=g().windowContent().shrink(12);
            g().textWrapped(content.takeTop(54),pathToUtf8(browserRecycle_->path));
            g().textWrapped(content.cutTop(55).takeTop(44),
                L(browserRecycle_->directory?"This moves the folder and its contents to the system trash.":
                                               "This moves the file to the system trash."),g().theme().textDim);
            gui::Row buttons(content.takeBottom(24));
            if(g().button(L("Cancel"),buttons.fromRight(84)) || g().keyDownAny(gui::Key::Escape))open=false;
            confirmed=open && g().button(L(browserTrashConfirm),buttons.fromRight(154),gui::ButtonStyle::Danger);
        }
        g().endModal();
        if(confirmed){
            try{recycleBrowserAsset(*browserRecycle_);}
            catch(const std::exception &e){status_=L(e.what());}
        }
        if(confirmed || !open){browserRecycle_.reset();g().requestRedraw();}
    }
}

void AppShell::drawEditHistory(gui::Rect area) {
    using gui::Icon;
    using gui::Rect;
    constexpr const char *labels[] = {
        "Edit project", "Add notes", "Delete notes", "Move notes", "Adjust note pitch", "Move and retune notes",
        "Resize notes", "Adjust note velocity", "Edit note expression", "Change note color", "Mute or unmute notes",
        "Edit notes", "Add tracks", "Delete tracks", "Edit tracks", "Add patterns", "Delete patterns", "Edit patterns",
        "Add clips", "Delete clips", "Edit clips", "Edit markers", "Edit automation", "Edit tempo", "Edit mixer", "Edit tuning"
    };
    static_assert(std::size(labels)==std::size_t(History::Action::EditTuning)+1);
    const auto &theme=g().theme();
    const bool busy=recordingOwnsTimeline() || exportFuture_.valid();
    gui::Row tools(area.takeTop(24),4);
    const auto half=(area.w-tools.gap)*.5f;
    const auto undo=tools.next(half),redo=tools.next(half);
    if(guide_.open && guide_.wanted=="browser-history" && !guide_.observed && !busy){
        if(guide_.armed && history_.canRedo()){
            guideMark("browser-history",redo);
            guide_.prompt="Click Redo or press Ctrl+Shift+Z now. Do not make another edit until this one is back.";
        }else if(history_.canUndo()){
            guideMark("browser-history",undo);
            guide_.prompt="Click Undo or press Ctrl+Z once. Watch the last change disappear. Next you will put it back.";
        }
    }
    if(g().button(L("Undo"),undo,gui::ButtonStyle::Normal,!busy && history_.canUndo()))restoreHistory(false);
    if(g().button(L("Redo"),redo,gui::ButtonStyle::Normal,!busy && history_.canRedo()))restoreHistory(true);
    const auto list=area.cutTop(28);
    g().inset(list);
    const auto actions=history_.actions();
    constexpr float rowHeight=24;
    const auto view=list.shrink(1);
    const float contentHeight=float(actions.size()+1)*rowHeight+4;
    auto &scroll=browserScroll_[std::size_t(BrowserTab::History)];
    if(historyFollowLatest_){
        scroll=std::max(0.f,contentHeight-view.h);
        historyFollowLatest_=false;
    }
    const auto origin=g().beginScroll("edit-history",view,contentHeight,scroll);
    const auto skip=std::size_t(std::max(0.f,view.y-origin.y-2-rowHeight)/rowHeight);
    std::ptrdiff_t jump=0;
    for(std::size_t index=skip;index<actions.size();++index){
        const Rect row{view.x,origin.y+2+float(index+1)*rowHeight,view.w-(contentHeight>view.h?10.f:0.f),rowHeight};
        if(row.y>=view.bottom())break;
        const bool applied=history_.actionApplied(index);
        const bool latest=applied && (index+1==actions.size() || !history_.actionApplied(index+1));
        const auto steps=history_.stepsToAction(index);
        const auto press=g().behavior(g().id("edit-history-"+std::to_string(index)),row,!busy && steps && *steps!=0);
        if(press.clicked)jump=*steps;
        if(latest){
            g().dl().fill(row,theme.selection);
            g().dl().fill({row.x,row.y,2,row.h},theme.accent);
        }else if(press.hovered)g().dl().fill(row,theme.hover);
        if(!applied)g().icon({row.x+5,row.y+5,14,14},Icon::Undo,theme.textDim);
        const auto label=L(labels[std::size_t(actions[index])]);
        g().label(row.cutLeft(24).cutRight(4),label,latest?theme.textBright:applied?theme.text:theme.textDim,theme.smallFont);
        if(g().hoverable(row))g().hint(!steps?L("This state is outside the undo range."):latest?label:L("Return to this edit"));
    }
    const Rect reset{view.x,origin.y+2,view.w-(contentHeight>view.h?10.f:0.f),rowHeight};
    const auto atReset=history_.atReset();
    const auto jumpToReset=g().behavior(g().id("edit-history-reset"),reset,!busy && !atReset);
    if(atReset){
        g().dl().fill(reset,theme.selection);
        g().dl().fill({reset.x,reset.y,2,reset.h},theme.accent);
    }else if(jumpToReset.hovered)g().dl().fill(reset,theme.hover);
    g().icon({reset.x+5,reset.y+5,14,14},Icon::Home,atReset?theme.accent:theme.textDim);
    g().label(reset.cutLeft(24).cutRight(4),L("Last reset"),atReset?theme.textBright:theme.text,theme.smallFont);
    if(g().hoverable(reset))g().hint(L("Return to the state when this project was opened or created"));
    if(!editHistoryLimit_)g().label(view.cutTop(rowHeight+4),L("Edit history is off"),theme.textDim,theme.smallFont,gui::Align::Center);
    g().endScroll();
    if(jumpToReset.clicked){
        const auto before=document_;
        if(history_.returnToReset(document_))finishHistoryRestore(before,false);
        g().requestRedraw();
    }else if(jump){
        restoreHistory(jump>0,std::size_t(jump>0?jump:-jump));
        g().requestRedraw();
    }
}

void AppShell::browser(gui::Rect area) {
    using gui::Icon;
    using gui::Rect;
    const auto &t = g().theme();
    g().dl().fill(area, t.panelDark);
    const Rect header=area.takeTop(28);
    g().dl().gradient(header, t.panelLight, t.panel);
    g().dl().hline(header.x, header.right(), header.bottom() - 1, t.border);
    gui::Row tabs(header.shrink(4,2),2);
    const auto tabWidth=(tabs.area.w-4)/3;
    const auto tab=[&](BrowserTab mode,const char *key,const char *label){
        const auto cell=tabs.next(tabWidth);
        const auto press=g().behavior(g().id(key),cell);
        if(press.clicked){
            browserTab_=mode;
            if(mode==BrowserTab::History)historyFollowLatest_=true;
        }
        const bool active=browserTab_==mode;
        if(!active && guide_.open){
            if(mode==BrowserTab::Files)guideMark("browser-preview",cell);
            if(mode==BrowserTab::History)guideMark("browser-history",cell);
        }
        if(active || press.hovered)g().dl().roundFill(cell,2,active?t.selection:t.hover);
        if(active)g().dl().hline(cell.x+3,cell.right()-3,cell.bottom()-1,t.accent);
        g().label(cell,L(label),active?t.textBright:t.text,t.smallFont,gui::Align::Center);
    };
    tab(BrowserTab::Files,"browser-files-tab","Browser");
    tab(BrowserTab::History,"browser-history-tab","History");
    tab(BrowserTab::Favorites,"browser-favorites-tab","Favorites");

    const bool files=browserTab_==BrowserTab::Files;
    Rect body=area.cutTop(header.h).shrink(4,4);
    if(browserTab_==BrowserTab::History){
        drawEditHistory(body);
        return;
    }
    gui::Row searchRow(body.takeTop(22),2);
    if(g().iconButton("browser-preview",Icon::Headphones,searchRow.fromRight(22),autoPreview_,L("Preview on click"))) {
        autoPreview_=!autoPreview_;
        if(!autoPreview_)stopAssetPreview();
    }
    if(g().textField("browser-search",searchRow.rest(),browserSearch_,L("Search files and folders"))){
        browserScroll_[std::size_t(browserTab_)]=0;
        if(files)browserResourceScroll_=0;
    }
    body=body.cutTop(26);
    const auto search=foldBrowserText(browserSearch_);
    std::vector<const BrowserTag *> matchingTags;
    if(!search.empty())
        for(const auto &tag:browserTags_)
            if(foldBrowserText(tag.name).find(search)!=std::string::npos)matchingTags.push_back(&tag);
    const auto matches=[&](const AssetEntry &entry){
        if (search.empty() || foldBrowserText(pathToUtf8(files?entry.path.filename():entry.path)).find(search)!=std::string::npos)
            return true;
        if (const auto *plugin=factoryPluginAt(entry.path,base_);plugin && foldBrowserText(plugin->name).find(search)!=std::string::npos)
            return true;
        return std::ranges::any_of(matchingTags,[&](const auto *tag){
                return std::ranges::any_of(tag->assets,[&](const auto &asset){return sameBrowserPath(asset,entry.path);});
            });
    };
    // Keep the library, the local folder and Favorites independent. A search
    // can reach a file in any category without changing its expansion state.
    struct ResourceRow {BrowserResourceGroup *group; const AssetEntry *file; int depth;};
    std::vector<ResourceRow> library;
    std::size_t resourceCount=0;
    int guideRow=-1;
    const bool guideSample=guide_.open && guide_.wanted=="browser-preview" && files && !guide_.observed;
    const auto practice=guideSample?base_/examples::practiceWave:std::filesystem::path{};
    const auto appendGroup = [&](auto &&self, BrowserResourceGroup &group, int depth, bool matchParent) -> void {
        if (search.empty()) {
            if (guideSample && !group.expanded && (group.folder=="resources/samples" ||
                base_/pathFromUtf8(group.folder)==practice.parent_path())) guideRow=int(library.size());
            library.push_back({&group,nullptr,depth});
            if (!group.expanded) return;
        }
        const bool matchGroup=matchParent || search.empty() ||
            foldBrowserText(L(group.title.c_str())).find(search)!=std::string::npos ||
            foldBrowserText(group.folder).find(search)!=std::string::npos;
        for(auto &child:group.children)self(self,child,depth+1,matchGroup);
        for(const auto &entry:group.entries) {
            if (!matchGroup && !matches(entry)) continue;
            if (guideSample && entry.path==practice) guideRow=int(library.size());
            library.push_back({&group,&entry,depth+1});
        }
    };
    for (auto &group:browserResources_) {
        resourceCount+=group.count;
        if(files)appendGroup(appendGroup,group,0,false);
    }
    const auto headerButton=[&](const char *key,Rect r,Icon icon,const char *title,bool open,std::string count){
        auto press=g().behavior(g().id(key),r);
        auto &draw=g().dl();
        if(press.hovered)draw.fill(r,t.hover);
        else draw.gradient(r,t.panelLight,t.panel);
        draw.hline(r.x,r.right(),r.bottom()-1,t.border);
        g().icon(r.takeLeft(16).centered(14,14),open?Icon::ChevronDown:Icon::ChevronRight,t.text);
        g().icon(r.cutLeft(17).takeLeft(16).centered(14,14),icon,t.accent);
        const float countWidth=count.empty()?4.f:std::max(24.f,g().font().measure(count,t.smallFont)+9.f);
        g().label(r.cutLeft(37).cutRight(countWidth),L(title),t.textBright,t.smallFont);
        if(!count.empty())g().label(r.takeRight(countWidth).cutRight(5),count,t.textDim,t.smallFont,gui::Align::Right);
        return press.clicked;
    };
    const auto resourcesButton=body.takeTop(25);
    const bool needLibrary=guideSample && (!browserResourcesOpen_ || !search.empty());
    if(needLibrary){
        guideMark("browser-preview",resourcesButton);
        guide_.prompt=search.empty()?"Click Built-in resources below the search box.":
            "Click Built-in resources to clear the search and show all categories.";
    }
    if(headerButton("browser-resources",resourcesButton,Icon::FolderOpen,"Built-in resources",files && browserResourcesOpen_,
                    std::to_string(files && !search.empty()?library.size():resourceCount))){
        if(!files || needLibrary)showResourceLibrary();
        else browserResourcesOpen_=!browserResourcesOpen_;
    }
    body=body.cutTop(26);
    const bool showLibrary=files && browserResourcesOpen_;
    const bool selectedResource=showLibrary && !selectedAsset_.empty() &&
        std::ranges::any_of(library,[&](const auto &row){return row.file && sameBrowserPath(row.file->path,selectedAsset_);});
    const bool sampleSelected=guideSample && !needLibrary && selectedResource && selectedAsset_==practice;
    const auto &entries=files?browserEntries_:browserFavorites_;
    if(!selectedAsset_.empty() && !selectedResource && ((files && !browserLocalOpen_) ||
       std::ranges::none_of(entries,[&](const auto &entry){return !entry.directory && sameBrowserPath(entry.path,selectedAsset_) && matches(entry);}))){
        if(assetPreview_ && sameBrowserPath(assetPreview_->file,selectedAsset_))stopAssetPreview();
        selectedAsset_.clear();
    }
    const bool stackedButtons=area.w<260;
    const bool selectedMidi=isMidiFile(selectedAsset_);
    const auto *selectedPlugin=factoryPluginAt(selectedAsset_,base_);
    const bool showFileActions=!selectedAsset_.empty();
    const auto help=L("Drag audio or MIDI to the playlist. Right-click a file for more actions.");
    const float helpHeight=g().wrappedHeight(body.w,help,t.smallFont);
    const float buttonHeight=showFileActions?(stackedButtons && !selectedMidi ? 74.f : 22.f):0.f;
    // A press must not move the row out from under a subsequent drag or double click.
    const float footer=std::max(stackedButtons?80.f:58.f,helpHeight+12.f);
    auto list=body.cutBottom(footer);
    const float rowH=22;
    std::filesystem::path navigate,selectedFile,activateFile;
    std::optional<AssetEntry> favorite,context;
    const auto drawEntry=[&](const AssetEntry &entry,Rect row) {
        const auto path=pathToUtf8(entry.path);
        gui::Gui::Scope scope(g(),path);
        const auto *plugin=factoryPluginAt(entry.path,base_);
        const auto name=plugin?std::string(plugin->name):entry.path.has_filename()?pathToUtf8(entry.path.filename()):path;
        const auto press=g().behavior(g().id("entry"),row.cutRight(23));
        const bool selected=(!selectedAsset_.empty() && sameBrowserPath(selectedAsset_,entry.path)) ||
            (browserContext_ && sameBrowserPath(browserContext_->path,entry.path));
        if (selected) {g().dl().fill(row, t.selection);g().dl().fill({row.x, row.y, 2, row.h}, t.accent);}
        else if (press.hovered) g().dl().fill(row, t.hover);
        const bool sf2 = !entry.directory && assetKind(entry.path) == "sf2";
        const auto icon=entry.directory?Icon::Folder:plugin?(plugin->effect?Icon::Mixer:Icon::Plugin):
                        sf2?Icon::SoundFont:Icon::AudioFile;
        g().icon({row.x+6,row.y+4,14,14},icon,entry.directory || plugin?t.accent:sf2?t.blue:t.green);
        g().label(row.cutLeft(25).cutRight(25),name,selected?t.textBright:t.text,t.smallFont);
        const bool starred=!files || std::ranges::any_of(browserFavorites_,[&](const auto &saved){return sameBrowserPath(saved.path,entry.path);});
        if(g().iconButton("favorite",starred?Icon::StarFilled:Icon::Star,row.takeRight(23),starred,
                          L(starred?"Remove from favorites":"Add to favorites"),true,t.yellow))favorite=entry;
        if (press.hovered) {
            if(plugin)g().hint(L(plugin->effect?
                "Double-click to add this effect to the selected mixer track or drag it to a mixer strip.":
                "Double-click to add this instrument or drag it to a channel to replace its sound."));
            else g().hint(path);
            if(g().font().measure(name,t.smallFont)>row.w-50)g().tooltip(name);
        }
        if(press.rightClicked || (g().pressed(1) && !g().anyActive() && g().hoverable(row.takeRight(23))))
            context=entry;
        if (press.pressed && !entry.directory) {
            selectedAsset_=entry.path;
            if(!press.doubleClicked)selectedFile=entry.path;
        }
        if (press.doubleClicked) {
            if (entry.directory) navigate = entry.path;
            else activateFile=entry.path;
        }
        if (!entry.directory && press.held && !g().dragging()) {
            const auto at = g().pressPosition();
            if (std::abs(g().mouse().x - at.x) + std::abs(g().mouse().y - at.y) > 6)
                g().startDrag(plugin ? (plugin->effect ? "factory-effect" : "factory-instrument") :
                              isMidiFile(entry.path) ? "midi-file" : "asset",path,name);
        }
    };
    if(showLibrary){
        gui::Gui::Scope scope(g(),"factory-resource-list");
        // Both section titles stay available even when a long list scrolls.
        const float content=std::max(1.f,float(library.size()))*rowH+4;
        const float room=std::max(0.f,list.h-(browserLocalOpen_?53.f:27.f));
        // Keep four local rows in reach on short screens, with room to scroll both lists.
        const float localReserve=std::min(room*2.f/3.f,4*rowH+6.f);
        const float height=browserLocalOpen_?std::min({content+2,std::ceil(room*.57f),room-localReserve}):room;
        const Rect box=list.takeTop(height), view=box.shrink(1);
        list=list.cutTop(height);
        g().inset(box);
        if(!view.empty()){
            if(guideRow>=0 && !sampleSelected && !needLibrary){
                const auto top=2+guideRow*rowH;
                if(top<browserResourceScroll_ || top+rowH>browserResourceScroll_+view.h)
                    browserResourceScroll_=std::max(0.f,top-(view.h-rowH)*.5f);
            }
            const auto origin=g().beginScroll("resources",view,content,browserResourceScroll_);
            for(std::size_t i=0;i<library.size();++i){
                const Rect row{view.x,origin.y+2+float(i)*rowH,view.w-(content>view.h?10.f:0.f),rowH};
                if(!row.overlaps(view))continue;
                auto [group,file,depth]=library[i];
                const auto item=row.cutLeft(search.empty()?std::min(10.f*depth, row.w*.25f):0.f);
                if(!sampleSelected && !needLibrary && int(i)==guideRow){
                    if(file){
                        guideMark("browser-preview",item.cutRight(23));
                        guide_.prompt="Left-click the highlighted audio file once. With headphones enabled it plays immediately. Double-click would load the sound.";
                    }else{
                        guide_.wanted=depth==0?"browser-samples":"browser-melodic";
                        guideMark(guide_.wanted,item);
                    }
                }
                if(file){
                    drawEntry(*file,item);
                    continue;
                }
                const auto press=g().behavior(g().id(group->folder),item,group->count!=0);
                if(press.hovered)g().dl().fill(row,t.hover);
                g().icon(item.takeLeft(16).centered(13,13),group->expanded?Icon::ChevronDown:Icon::ChevronRight,t.textDim);
                const auto icon=depth ? (group->expanded?Icon::FolderOpen:Icon::Folder) :
                    group->folder=="resources/preset-plugins"?Icon::Plugin:
                    group->folder=="resources/soundfonts"?Icon::SoundFont:Icon::Wave;
                g().icon(item.cutLeft(16).takeLeft(16).centered(14,14),icon,depth?t.accent:
                         icon==Icon::SoundFont?t.blue:icon==Icon::Wave?t.green:t.accent);
                const auto title=L(group->title.c_str());
                const auto count=std::to_string(group->count);
                const float countWidth=std::max(22.f,g().font().measure(count,t.smallFont)+9.f);
                const auto textArea=item.cutLeft(36).cutRight(countWidth);
                g().label(textArea,title,!group->count?t.textDim:group->expanded?t.textBright:t.text,t.smallFont);
                if(press.hovered && g().font().measure(title,t.smallFont)>textArea.w)g().tooltip(title);
                g().label(item.takeRight(countWidth).cutRight(5),count,t.textDim,t.smallFont,gui::Align::Right);
                if(press.clicked){
                    group->expanded=!group->expanded;
                    if(group->expanded){
                        const float top=2+float(i)*rowH;
                        const float bottom=top+(1+float(group->entries.size()+group->children.size()))*rowH;
                        browserResourceScroll_=std::min(top,std::max(browserResourceScroll_,bottom-view.h));
                    }
                    g().requestRedraw();
                }
            }
            if(library.empty())g().label(view,L(resourceCount?"No matches":"No built-in resources found"),t.textDim,t.smallFont,gui::Align::Center);
            g().endScroll();
        }
    }
    if(files) {
        if(headerButton("browser-local",list.takeTop(25),Icon::Folder,"Local files",browserLocalOpen_,{}))
            browserLocalOpen_=!browserLocalOpen_;
        list=list.cutTop(27);
    }
    if(files && browserLocalOpen_) {
        gui::Row pathRow(list.takeTop(22),1);
        if(g().iconButton("browser-folder",Icon::FolderOpen,pathRow.fromRight(22),false,L("Choose folder")))
            requestFile(FileDialogKind::Folder,[this](const std::filesystem::path &dir){openBrowserDirectory(dir);});
        if(g().iconButton("browser-refresh",Icon::Recovery,pathRow.fromRight(22),false,L("Refresh"))){
            refreshBrowser();
            refreshResourceLibrary();
        }
        if(g().iconButton("browser-up",Icon::Up,pathRow.fromRight(22),false,L("Up"),browserDirectory_.parent_path()!=browserDirectory_))
            openBrowserDirectory(browserDirectory_.parent_path());
        if(g().textField("browser-path",pathRow.rest(),browserPath_,{},true,true)){
            try{openBrowserDirectory(pathFromUtf8(browserPath_));}
            catch(const std::exception &error){status_=error.what();}
        }
        list=list.cutTop(26);
    }
    if((!files || browserLocalOpen_) && list.h>2){
        std::vector<const AssetEntry *> shown;
        for(const auto &entry:entries)if(matches(entry))shown.push_back(&entry);
        g().inset(list);
        const Rect view=list.shrink(1);
        const float contentHeight=float(shown.size())*rowH+4;
        const auto origin=g().beginScroll("browser-files",view,contentHeight,browserScroll_[std::size_t(browserTab_)]);
        for(std::size_t i=0;i<shown.size();++i){
            const Rect row{view.x,origin.y+2+float(i)*rowH,view.w-(contentHeight>view.h?10.f:0.f),rowH};
            if(row.overlaps(view))drawEntry(*shown[i],row);
        }
        g().endScroll();
        if(shown.empty()) {
            if(files && !browserError_.empty()){
                g().textWrapped(list.shrink(8),std::string(L("Folder unavailable."))+"\n"+L("Choose another folder or go up."),t.red,t.smallFont);
                if(g().hoverable(list))g().tooltip(browserError_);
            }else g().label(list,L(!entries.empty()?"No matches":files?"Empty folder":"No favorites yet"),
                           t.textDim,t.smallFont,gui::Align::Center);
        }
    }
    if(context && !g().dragging()){
        selectedAsset_=context->directory ? std::filesystem::path{} : context->path;
        browserContext_=std::move(context);
        g().openPopup("browser-context");
    }
    if(!navigate.empty())openBrowserDirectory(navigate);
    if(favorite){
        toggleBrowserFavorite(*favorite);
        if(!files && !selectedAsset_.empty() &&
           std::ranges::none_of(browserFavorites_,[&](const auto &saved){return sameBrowserPath(saved.path,selectedAsset_);}))selectedAsset_.clear();
    }
    if(!selectedFile.empty() && autoPreview_ && assetKind(selectedFile)=="sampler")previewAsset(selectedFile);
    if(!activateFile.empty()) {
        if(factoryPluginAt(activateFile,base_))useBrowserPlugin(activateFile);
        else if(isMidiFile(activateFile))beginMidiImport(activateFile, std::nullopt);
        else useAsset(activateFile,channelIndex_<document_.channels.size()?std::optional(channelIndex_):std::nullopt);
    }
    gui::Column foot(body.takeBottom(footer).cutTop(6),4);
    if(showFileActions && selectedMidi) {
        if(g().button(L("Import MIDI"), foot.next(22)))beginMidiImport(selectedAsset_, std::nullopt);
    } else if(showFileActions && selectedPlugin){
        const bool available=!recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid();
        if(selectedPlugin->effect) {
            const auto bus=std::size_t(mixerSelection_);
            if(bus<document_.mixer.size()) {
                char name[64];
                if(bus)std::snprintf(name,sizeof(name),L("Insert %d"),int(bus));
                else std::snprintf(name,sizeof(name),"%s",L("Master"));
                g().label(foot.next(22),name,t.textBright,t.smallFont,gui::Align::Center);
                if(g().button(L("Add to mixer"),foot.next(22),gui::ButtonStyle::Normal,available && document_.mixer[bus].effects.size()<8))
                    useBrowserPlugin(selectedAsset_,{},bus);
            }
        } else {
            if(g().button(L("Add channel"),foot.next(22),gui::ButtonStyle::Normal,available && document_.channels.size()<32))
                useBrowserPlugin(selectedAsset_);
            if(g().button(L("Replace channel"),foot.next(22),gui::ButtonStyle::Normal,available && channelIndex_<document_.channels.size()))
                useBrowserPlugin(selectedAsset_,channelIndex_);
        }
    } else if(showFileActions && !selectedAsset_.empty()){
        gui::Row buttons(foot.next(stackedButtons?74.f:22.f), 4);
        const float w = (buttons.area.w - 8) / 3;
        gui::Column vertical(buttons.area,4);
        const bool previewing=assetPreview_ && sameBrowserPath(assetPreview_->file,selectedAsset_);
        const auto previewBox=stackedButtons?vertical.next(22):buttons.next(w);
        if(sampleSelected) {
            guideMark("browser-preview",previewBox);
            guide_.prompt=previewing?"Listen for a few seconds, then click Stop below the file list.":
                "Click Preview below the file list to hear the selected sample without adding a channel.";
        }
        if (g().button(previewing?L("Stop"):L("Preview"),previewBox)) {
            if(previewing){
                stopAssetPreview();
                if(sampleSelected)guide_.observed=true;
            }
            else previewAsset(selectedAsset_);
        }
        const auto action=stackedButtons?vertical.next(22):buttons.next(w);
        if(selectedResource && assetKind(selectedAsset_)=="sampler"){
            if(g().button(L("Place audio at cursor"),action,gui::ButtonStyle::Normal,
                          !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid())){
                try{placeBrowserAsset(selectedAsset_);}
                catch(const std::exception &e){status_=L(e.what());}
            }
        }else if(g().button(L("Replace channel"),action,gui::ButtonStyle::Normal,
                            channelIndex_<document_.channels.size()))useAsset(selectedAsset_,channelIndex_);
        if (g().button(L("Add channel"),stackedButtons?vertical.next(22):buttons.next(w)))useAsset(selectedAsset_,{},true);
    }
    if(footer>=helpHeight+buttonHeight+12.f)g().textWrapped(foot.rest(),help,t.textDim,t.smallFont);
    browserContextMenu();
}
} // namespace cw
