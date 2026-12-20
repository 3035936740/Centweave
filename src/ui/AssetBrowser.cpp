// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/FileDialogs.h"
#include "platform/windows/WindowOwner.h"
#include "project/ResourceRelink.h"
#include "ui/AppShell.h"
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
                const auto path=pathFromUtf8(encoded);
                if(!path.is_absolute())continue;
                auto normalized=browserPath(path);
                if(std::ranges::none_of(tag->assets,[&](const auto &asset){return sameBrowserPath(asset,normalized);}))
                    tag->assets.push_back(std::move(normalized));
                continue;
            }
            if(type!='D' && type!='F')continue;
            const auto path=pathFromUtf8(encoded);
            if(!path.is_absolute() || (type=='F' && assetKind(path).empty() && !isMidiFile(path)))continue;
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
            output<<(entry.directory?'D':'F')<<' '<<std::quoted(pathToUtf8(entry.path))<<'\n';
        for(const auto &tag:tags){
            output<<"T "<<std::quoted(tag.name)<<'\n';
            for(const auto &asset:tag.assets)
                output<<"A "<<std::quoted(tag.name)<<' '<<std::quoted(pathToUtf8(asset))<<'\n';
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
            throw std::invalid_argument("Select an existing audio or SF2 file");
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
                                      std::span<InitialGraphPlugin> sources,std::unique_ptr<IInstrument> midiSeed) {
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
        if (!auditionDevice_ && !headlessAudio_)
            auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
        if(auditioning_ && auditionChannel_==source.id){keyboardChannel_=auditionChannelIndex_;return;}
        // A project preload leaves pending driver events for the first MIDI tick.
        detachMidiAudio(sources.empty());
        auditioning_=false;
        auditionChannel_.clear();
        if(auditionDevice_ && !auditionDevice_->stop()){
            auditionDevice_.reset();
            auditionGraph_.reset();
            throw std::runtime_error("Audio stop failed; check device connection.");
        }
        const auto rate=auditionDevice_?auditionDevice_->sampleRate():48000;
        const auto bridge=auditionDevice_?auditionDevice_->pluginBridgeFrames():512;
        const auto worker=pluginWorkerExecutable();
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
            auditionGraph_.reset();
            Document preview;
            preview.channels = {source};
            preview.mixer = document_.mixer;
            preview.masterGain = document_.masterGain;
            preview.patterns[0].notes.clear();
            auditionEngine_.prepare(preview, base_, rate, false, worker, bridge,
                                    false, directVst3PlaybackProtectionFrames, false, std::move(preloadedSf2), {}, sources);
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
        if (load.source.id == source.id && sameInstrumentSource(load.source, source) &&
            load.root == base_ && load.rate == rate && load.future.valid()) return !busy;
        if (busy) return false;
        keyboardSf2Load_.reset();
    }
    keyboardSf2Load_.emplace(Sf2KeyboardLoad{source, base_, rate,
        std::async(std::launch::async, [source, root = base_, rate] {
            return makeBuiltinInstrument(source, root, rate);
        })});
    return false;
}

void AppShell::sendKeyboardNote(double velocity) {
    std::unique_ptr<IInstrument> preloaded;
    if (!keyboardSf2PendingChannel_.empty()) {
        keyboardSf2PendingChannel_.clear();
        auto load = std::move(*keyboardSf2Load_);
        keyboardSf2Load_.reset();
        preloaded = load.future.get();
    }
    prepareKeyboardAudition(std::move(preloaded));
    if (!(keyboardMain_ ? engine_ : auditionEngine_)
            .previewNote(keyboardId_, keyboardChannel_, keyboardHz_, velocity, true))
        throw std::runtime_error("Audition queue is full");
    status_ = "Keyboard audition; release to stop the note.";
}

void AppShell::pollKeyboardSf2() {
    if(!rollWin_.open && keyboardSf2PendingChannel_.empty())return;
    try {
        const bool needsLoad=keyboardNeedsSf2();
        if(!keyboardSf2PendingChannel_.empty() &&
           (!needsLoad || document_.channels[channelIndex_].id!=keyboardSf2PendingChannel_)){
            keyboardOff();
            return;
        }
        if(!needsLoad)return;
        if (keyboardSf2Ready() && !keyboardSf2PendingChannel_.empty()) sendKeyboardNote();
    } catch (const std::exception &error) {
        keyboardSf2PendingChannel_.clear();
        keyboardId_ = 0;
        keyboardHz_ = 0;
        activeKey_ = -1;
        typingPianoKey_ = gui::Key::None;
        status_ = error.what();
    }
}

void AppShell::keyboardOn(double hz, double velocity) {
    if(audioExportActive() || latencyProbe_ || (rollPreview_ && !auditioning_))return;
    try {
        keyboardOff();
        if (velocity <= 0.) return;
        if (!device_ && !headlessAudio_)
            throw std::runtime_error("No audio device. WAV export is available.");
        keyboardId_ = AudioEngine::keyboardPreviewBit | previewCounter_++;
        keyboardHz_ = hz;
        if (keyboardNeedsSf2()) {
            if (!auditionDevice_ && !headlessAudio_)
                auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
            keyboardSf2PendingChannel_ = document_.channels[channelIndex_].id;
            if (!keyboardSf2Ready()) {
                status_ = L("Loading SoundFont for audition...");
                return;
            }
        }
        sendKeyboardNote(velocity);
    } catch (const std::exception &error) {
        keyboardSf2PendingChannel_.clear();
        keyboardId_ = 0;
        keyboardHz_ = 0;
        status_ = error.what();
    }
}
void AppShell::keyboardOff() {
    typingPianoKey_ = gui::Key::None;
    if (!keyboardSf2PendingChannel_.empty()) {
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
    const bool available=!error && (entry.directory ? std::filesystem::is_directory(state) : std::filesystem::is_regular_file(state));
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
        case Action::Replace:useAsset(path,channelIndex_);break;
        case Action::Add:useAsset(path,{},true);break;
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
    if(g().button(L("Undo"),tools.next(half),gui::ButtonStyle::Normal,!busy && history_.canUndo()))restoreHistory(false);
    if(g().button(L("Redo"),tools.next(half),gui::ButtonStyle::Normal,!busy && history_.canRedo()))restoreHistory(true);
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
    if(files){
        gui::Row pathRow(body.takeTop(22),1);
        if(g().iconButton("browser-folder",Icon::FolderOpen,pathRow.fromRight(22),false,L("Choose folder")))
            requestFile(FileDialogKind::Folder,[this](const std::filesystem::path &dir){openBrowserDirectory(dir);});
        if(g().iconButton("browser-refresh",Icon::Recovery,pathRow.fromRight(22),false,L("Refresh")))refreshBrowser();
        if(g().iconButton("browser-up",Icon::Up,pathRow.fromRight(22),false,L("Up"),browserDirectory_.parent_path()!=browserDirectory_))
            openBrowserDirectory(browserDirectory_.parent_path());
        if(g().textField("browser-path",pathRow.rest(),browserPath_,{},true,true)){
            try{openBrowserDirectory(pathFromUtf8(browserPath_));}
            catch(const std::exception &error){status_=L(error.what());}
        }
        body=body.cutTop(26);
    }
    gui::Row searchRow(body.takeTop(22),2);
    if(g().iconButton("browser-preview",Icon::Headphones,searchRow.fromRight(22),autoPreview_,L("Preview on click"))) {
        autoPreview_=!autoPreview_;
        if(!autoPreview_)stopAssetPreview();
    }
    g().textField("browser-search",searchRow.rest(),browserSearch_,L("Search files and folders"));
    body=body.cutTop(26);
    const bool stackedButtons=area.w<260;
    const auto help=L("Right-click for asset actions. Drag files into Channels or onto the piano roll.");
    const auto search=foldBrowserText(browserSearch_);
    const auto &entries=files?browserEntries_:browserFavorites_;
    std::vector<const BrowserTag *> matchingTags;
    if(!search.empty())
        for(const auto &tag:browserTags_)
            if(foldBrowserText(tag.name).find(search)!=std::string::npos)matchingTags.push_back(&tag);
    std::vector<const AssetEntry *> shown;
    for(const auto &entry:entries)
        if(search.empty() || foldBrowserText(pathToUtf8(files?entry.path.filename():entry.path)).find(search)!=std::string::npos ||
           std::ranges::any_of(matchingTags,[&](const auto *tag){
               return std::ranges::any_of(tag->assets,[&](const auto &asset){return sameBrowserPath(asset,entry.path);});
           }))
            shown.push_back(&entry);
    if(!selectedAsset_.empty() && std::ranges::none_of(shown,[&](const auto *entry){return !entry->directory && sameBrowserPath(entry->path,selectedAsset_);}))selectedAsset_.clear();
    const bool selectedMidi = isMidiFile(selectedAsset_);
    const bool showFileActions=!selectedAsset_.empty();
    const float helpHeight=g().wrappedHeight(body.w,help,t.smallFont);
    const float buttonHeight=showFileActions?(stackedButtons && !selectedMidi ? 74.f : 22.f):0.f;
    const float footer=std::max(showFileActions?80.f:52.f,helpHeight+buttonHeight+12);
    const Rect list = body.cutBottom(footer);
    g().inset(list);
    const float rowH=22;
    const Rect view = list.shrink(1);
    const float contentHeight=float(shown.size())*rowH+4;
    const auto origin=g().beginScroll("browser-files",view,contentHeight,browserScroll_[std::size_t(browserTab_)]);
    std::filesystem::path navigate,selectedFile,activateFile;
    std::optional<AssetEntry> favorite;
    std::optional<AssetEntry> context;
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const auto &entry = *shown[i];
        const Rect row{view.x,origin.y+2+float(i)*rowH,view.w-(contentHeight>view.h?10.f:0.f),rowH};
        if (row.bottom() < view.y || row.y > view.bottom())
            continue;
        const auto path=pathToUtf8(entry.path);
        gui::Gui::Scope scope(g(),path);
        const auto name=entry.path.has_filename()?pathToUtf8(entry.path.filename()):path;
        const auto press=g().behavior(g().id("entry"),row.cutRight(23));
        const bool selected=(!selectedAsset_.empty() && sameBrowserPath(selectedAsset_,entry.path)) ||
            (browserContext_ && sameBrowserPath(browserContext_->path,entry.path));
        if (selected) {g().dl().fill(row, t.selection);g().dl().fill({row.x, row.y, 2, row.h}, t.accent);}
        else if (press.hovered) g().dl().fill(row, t.hover);
        const bool sf2 = !entry.directory && assetKind(entry.path) == "sf2";
        g().icon({row.x+6,row.y+4,14,14},entry.directory?Icon::Folder:sf2?Icon::SoundFont:Icon::AudioFile,entry.directory?t.accent:sf2?t.blue:t.green);
        g().label(row.cutLeft(25).cutRight(25),name,selected?t.textBright:t.text,t.smallFont);
        const bool starred=!files || std::ranges::any_of(browserFavorites_,[&](const auto &saved){return sameBrowserPath(saved.path,entry.path);});
        if(g().iconButton("favorite",starred?Icon::StarFilled:Icon::Star,row.takeRight(23),starred,
                          L(starred?"Remove from favorites":"Add to favorites"),true,t.yellow))favorite=entry;
        if (press.hovered) g().hint(path);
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
                g().startDrag(isMidiFile(entry.path) ? "midi-file" : "asset",path,name);
        }
    }
    g().endScroll();
    if(context && !g().dragging()){
        selectedAsset_=context->directory ? std::filesystem::path{} : context->path;
        browserContext_=std::move(context);
        g().openPopup("browser-context");
    }
    if (shown.empty()) {
        if(files && !browserError_.empty()) {
            g().textWrapped(list.shrink(8),std::string(L("Folder unavailable."))+"\n"+L("Choose another folder or go up."),t.red,t.smallFont);
            if(g().hoverable(list))g().tooltip(browserError_);
        }else g().label(list,L(!entries.empty()?"No matches":files?"Empty folder":"No favorites yet"),
                       t.textDim,t.smallFont,gui::Align::Center);
    }
    if(!navigate.empty())openBrowserDirectory(navigate);
    if(favorite){
        toggleBrowserFavorite(*favorite);
        if(!files && !selectedAsset_.empty() &&
           std::ranges::none_of(browserFavorites_,[&](const auto &saved){return sameBrowserPath(saved.path,selectedAsset_);}))selectedAsset_.clear();
    }
    if(!selectedFile.empty() && autoPreview_ && assetKind(selectedFile)=="sampler")previewAsset(selectedFile);
    if(!activateFile.empty()) {
        if(isMidiFile(activateFile))beginMidiImport(activateFile, std::nullopt);
        else useAsset(activateFile,channelIndex_<document_.channels.size()?std::optional(channelIndex_):std::nullopt);
    }
    gui::Column foot({list.x, list.bottom() + 6, list.w, footer - 6}, 4);
    if(showFileActions && selectedMidi) {
        if(g().button(L("Import MIDI"), foot.next(22)))beginMidiImport(selectedAsset_, std::nullopt);
    } else if(showFileActions && !selectedAsset_.empty()){
        gui::Row buttons(foot.next(stackedButtons?74.f:22.f), 4);
        const float w = (buttons.area.w - 8) / 3;
        gui::Column vertical(buttons.area,4);
        const bool previewing=assetPreview_ && sameBrowserPath(assetPreview_->file,selectedAsset_);
        if (g().button(previewing?L("Stop"):L("Preview"),stackedButtons?vertical.next(22):buttons.next(w))) {
            if(previewing)stopAssetPreview();
            else previewAsset(selectedAsset_);
        }
        if (g().button(L("Replace channel"),stackedButtons?vertical.next(22):buttons.next(w),gui::ButtonStyle::Normal,
                       channelIndex_<document_.channels.size()))useAsset(selectedAsset_,channelIndex_);
        if (g().button(L("Add channel"),stackedButtons?vertical.next(22):buttons.next(w)))useAsset(selectedAsset_,{});
    }
    g().textWrapped(foot.rest(),help,t.textDim,t.smallFont);
    browserContextMenu();
}
} // namespace cw
