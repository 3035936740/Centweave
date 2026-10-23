// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "platform/windows/FileDialogs.h"
#include "core/Paths.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
namespace cw {
void AppShell::startSpectrumAnalysis(){
    if(spectrumFuture_.valid() || spectralRenderFuture_.valid())return;
    const auto path=spectrumPath_;const auto settings=spectrumSettings_;spectrumError_.clear();spectrumResult_.reset();spectrumSelection_.clear();spectrumFrame_=-1;spectrumSelectionFrame_=-2;spectrumResultPath_=path;
    spectralRegions_.clear();spectralRegionUndo_.clear();spectralRegionRedo_.clear();spectralRegionIndex_=-1;spectralRegionDragging_=false;spectralRenderedPath_.clear();
    spectrumFuture_=std::async(std::launch::async,[path,settings]{return analyzeSpectrum(SampleAsset::load(path),settings);});
}
void AppShell::selectSpectrumFrame(int frame){
    if(!spectrumResult_)return;frame=std::clamp(frame,-1,int(spectrumResult_->times.size())-1);spectrumFrame_=frame;
    if(spectrumSelectionFrame_!=frame){const auto &peaks=frame<0?spectrumResult_->peaks:spectrumResult_->framePeaks[std::size_t(frame)];spectrumSelection_.assign(peaks.size(),true);spectrumSelectionFrame_=frame;}
}
void AppShell::importSpectralPeaks(){
    if(!spectrumResult_ || spectrumFuture_.valid())return;
    if(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error("Finish recording or export before importing spectral notes");
    selectSpectrumFrame(spectrumFrame_);const auto &source=spectrumFrame_<0?spectrumResult_->peaks:spectrumResult_->framePeaks[std::size_t(spectrumFrame_)];
    std::vector<SpectralPeak> peaks;for(std::size_t i=0;i<source.size();++i)if(i<spectrumSelection_.size() && spectrumSelection_[i])peaks.push_back(source[i]);
    if(peaks.empty())return;
    commitSpectralNotes(spectralPeakNotes(peaks,document_.channels[channelIndex_].id),L("Spectral peaks"));
}
void AppShell::commitSpectralNotes(std::vector<Note> notes,std::string name){
    if(notes.empty())return;if(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error("Finish recording or export before importing spectral notes");
    stop();auto before=document_;auto next=document_;Pattern pattern;pattern.id=newId();pattern.name=std::move(name);pattern.notes=std::move(notes);
    Clip clip;clip.id=newId();clip.patternId=pattern.id;clip.channelId=next.channels[channelIndex_].id;clip.start=Beat::fromDouble(std::max(0.,seekBeat_));double length=1./480;for(const auto &note:pattern.notes)length=std::max(length,note.start.value()+note.duration.value());clip.length=Beat::fromDouble(length);clip.row=int(channelIndex_);
    next.patterns.push_back(std::move(pattern));next.clips.push_back(clip);validate(next);document_=std::move(next);patternIndex_=document_.patterns.size()-1;clipSelection_=clip.id;selected_=document_.patterns.back().notes.front().id;noteSelection_.clear();for(const auto &note:document_.patterns.back().notes)noteSelection_.insert(note.id);changed(std::move(before));status_=L("Spectral notes imported without pitch quantization");
}
void AppShell::importSpectralTracks(){
    if(!spectrumResult_ || spectrumFuture_.valid())return;
    commitSpectralNotes(spectralTrackNotes(spectrumResult_->tracks,document_.channels[channelIndex_].id,TempoMap(document_),std::max(0.,seekBeat_)),L("Spectral tracks"));
}

void AppShell::startSpectralRender(const std::filesystem::path &output){
    if(!spectrumResult_ || spectrumFuture_.valid() || spectralRenderFuture_.valid())return;
    const auto input=spectrumResultPath_;
    SpectralResynthesisSettings settings;
    settings.fftSize=spectrumResult_->fftSize;settings.startSeconds=spectrumResult_->times.front();
    settings.durationSeconds=spectrumResult_->analyzedSeconds;
    settings.lowerHz=spectralLowerHz_;settings.upperHz=spectralUpperHz_;settings.gainDb=spectralGainDb_;settings.regions=spectralRegions_;
    spectralCancel_.store(false);spectrumError_.clear();spectralRenderedPath_.clear();
    spectralRenderFuture_=std::async(std::launch::async,[input,output,settings,this]{
        auto result=resynthesizeSpectrum(SampleAsset::load(input),settings,&spectralCancel_);
        if(spectralCancel_.load())throw std::runtime_error("Spectral resynthesis cancelled");
        saveSpectralWav(result,output);return output;
    });
}
void AppShell::importSpectralAudio(){
    if(spectralRenderedPath_.empty() || spectralRenderFuture_.valid())return;
    if(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error("Finish recording or export before importing spectral notes");
    importAudioClip(spectralRenderedPath_,std::max(0.,seekBeat_),int(channelIndex_));
}

void AppShell::spectrumPanel(){
    if(spectrumFuture_.valid() && spectrumFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){try{spectrumResult_=spectrumFuture_.get();spectrumSelection_.assign(spectrumResult_->peaks.size(),true);}catch(const std::exception &e){spectrumError_=e.what();}}
    if(spectralRenderFuture_.valid() && spectralRenderFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){try{spectralRenderedPath_=spectralRenderFuture_.get();spectralRenderedStale_=false;}catch(const std::exception &e){spectrumError_=e.what();}}
    if(!spectrumOpen_){spectralRegionPanel();return;}
    ImGui::SetNextWindowSize(ImVec2(760,820),ImGuiCond_FirstUseEver);
    if(!ImGui::Begin(L("Spectrum analysis"),&spectrumOpen_)){ImGui::End();spectralRegionPanel();return;}
    const bool busy=spectrumFuture_.valid() || spectralRenderFuture_.valid();ImGui::BeginDisabled(busy);
    if(ImGui::Button(L("Choose audio for analysis"))){auto path=chooseAudioFile();if(!path.empty())spectrumPath_=path;}
    ImGui::SameLine();if(ImGui::Button(L("Use current sample")) && document_.channels[channelIndex_].kind=="sampler")spectrumPath_=sf2Path();
    ImGui::TextWrapped("%s",pathToUtf8(spectrumPath_).c_str());
    ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Analysis start / seconds"),&spectrumSettings_.startSeconds);ImGui::SameLine();ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Analysis duration / seconds"),&spectrumSettings_.durationSeconds);
    const char *sizes[]{"2048","4096","8192","16384","32768","65536"};int selected=0;for(int i=0;i<6;++i)if(spectrumSettings_.fftSize==(2048u<<i))selected=i;
    ImGui::SetNextItemWidth(140);if(ImGui::Combo("FFT",&selected,sizes,6)){spectrumSettings_.fftSize=2048u<<selected;spectrumSettings_.hop=spectrumSettings_.fftSize/4;}
    ImGui::SameLine();ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Peak threshold / dB"),&spectrumSettings_.thresholdDb);
    ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Track match / cents"),&spectrumSettings_.tracking.toleranceCents);
    ImGui::BeginDisabled(spectrumPath_.empty());if(ImGui::Button(L("Analyze spectrum")))try{startSpectrumAnalysis();}catch(const std::exception &e){spectrumError_=e.what();}ImGui::EndDisabled();ImGui::EndDisabled();
    if(busy)ImGui::TextUnformatted(L(spectralRenderFuture_.valid()?"Resynthesizing in background...":"Analyzing in background..."));if(!spectrumError_.empty())ImGui::TextWrapped("%s",spectrumError_.c_str());
    if(spectrumResult_){const auto &r=*spectrumResult_;const auto bins=r.averageDb.size();const auto low=std::max(20.,spectrumSettings_.minimumHz),high=std::min(spectrumSettings_.maximumHz,r.sampleRate*.5);
        ImGui::TextWrapped("%s: %s",L("Analyzed audio"),pathToUtf8(spectrumResultPath_).c_str());
        ImGui::Text("%s: %zu / %s: %.3f Hz",L("STFT windows"),r.times.size(),L("Bin width"),double(r.sampleRate)/r.fftSize);
        ImGui::SameLine();ImGui::Text("%s: %zu",L("Tracked notes"),r.tracks.size());
        if(r.truncated)ImGui::TextWrapped("%s",L("Analysis window limit reached; shorten range or increase FFT size"));
        ImGui::SetNextItemWidth(250);ImGui::SliderInt(L("STFT frame (-1 = average)"),&spectrumFrame_,-1,int(r.times.size())-1);selectSpectrumFrame(spectrumFrame_);
        if(spectrumFrame_>=0)ImGui::Text("%s: %.6f s",L("Window start"),r.times[std::size_t(spectrumFrame_)]);
        const auto *values=spectrumFrame_<0?r.averageDb.data():r.stftDb.data()+std::size_t(spectrumFrame_)*bins;
        if(ImGui::BeginTabBar("##spectrum-view")){
        if(ImGui::BeginTabItem(L("Spectrum"))){
        if(high>low){
            ImGui::InvisibleButton("##spectrum-graph",ImVec2(ImGui::GetContentRegionAvail().x,160));const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();auto *draw=ImGui::GetWindowDrawList();draw->AddRectFilled(a,b,ImGui::GetColorU32(ImGuiCol_FrameBg),4);
            for(int db=-100;db<=0;db+=20){const auto y=b.y-(b.y-a.y)*(db+100)/100;draw->AddLine(ImVec2(a.x,y),ImVec2(b.x,y),ImGui::GetColorU32(ImGuiCol_Border));}
            for(double hz:{20.,50.,100.,200.,500.,1000.,2000.,5000.,10000.,20000.})if(hz>=low && hz<=high){const auto x=a.x+float(std::log(hz/low)/std::log(high/low))*(b.x-a.x);draw->AddLine(ImVec2(x,a.y),ImVec2(x,b.y),ImGui::GetColorU32(ImGuiCol_Border));const auto label=std::to_string(int(hz));draw->AddText(ImVec2(std::min(x+2,b.x-ImGui::CalcTextSize(label.c_str()).x),b.y-15),ImGui::GetColorU32(ImGuiCol_TextDisabled),label.c_str());}
            ImVec2 previous{};for(int x=0;x<512;++x){const auto hz=low*std::pow(high/low,double(x)/511);const auto bin=std::min(bins-1,std::size_t(hz*r.fftSize/r.sampleRate));const ImVec2 point(a.x+(b.x-a.x)*x/511,b.y-(b.y-a.y)*float((std::clamp(values[bin],-100.f,0.f)+100)/100));if(x)draw->AddLine(previous,point,ImGui::GetColorU32(ImGuiCol_CheckMark),1.5);previous=point;}
            ImGui::Text("%.0f - %.0f Hz / -100 - 0 dB",low,high);
        }
        ImGui::EndTabItem();}
        const bool heatmap=ImGui::BeginTabItem(L("Spectrogram"));{const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();spectrumHeatmapTabBox_={a.x,a.y,b.x,b.y};}
        if(heatmap){
            ImGui::InvisibleButton("##spectrogram-canvas",ImVec2(ImGui::GetContentRegionAvail().x,160));const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();spectrumHeatmapBox_={a.x,a.y,b.x,b.y};auto *draw=ImGui::GetWindowDrawList();
            std::vector<double> boundaries(r.times.size()+1);boundaries.back()=r.analyzedSeconds;
            for(std::size_t i=1;i<r.times.size();++i)boundaries[i]=std::min(r.analyzedSeconds,(r.times[i-1]+r.times[i])*.5-r.times.front()+double(r.fftSize)/(2*r.sampleRate));
            for(std::size_t frame=0;frame<r.times.size();++frame)for(unsigned row=0;row<r.heatmapRows;++row){const auto intensity=std::clamp((r.heatmapDb[frame*r.heatmapRows+row]+100)/100,0.f,1.f);const auto blend=intensity<.5f?intensity*2:(intensity-.5f)*2;const ImVec4 first=intensity<.5f?ImVec4(.04f,.06f,.1f,1):ImVec4(.18f,.3f,.65f,1),last=intensity<.5f?ImVec4(.18f,.3f,.65f,1):ImVec4(1,.82f,.24f,1);const auto color=ImGui::ColorConvertFloat4ToU32(ImVec4(first.x+(last.x-first.x)*blend,first.y+(last.y-first.y)*blend,first.z+(last.z-first.z)*blend,1));const auto left=a.x+(b.x-a.x)*float(boundaries[frame]/r.analyzedSeconds),right=a.x+(b.x-a.x)*float(boundaries[frame+1]/r.analyzedSeconds);const auto bottom=b.y-(b.y-a.y)*row/r.heatmapRows,top=b.y-(b.y-a.y)*(row+1)/r.heatmapRows;draw->AddRectFilled(ImVec2(left,top),ImVec2(right+.2f,bottom+.2f),color);}
            if(r.maximumHz>r.minimumHz)for(double hz:{100.,1000.,10000.})if(hz>=r.minimumHz && hz<=r.maximumHz){const auto y=b.y-float((std::log(hz)-std::log(r.minimumHz))/(std::log(r.maximumHz)-std::log(r.minimumHz)))*(b.y-a.y);draw->AddLine(ImVec2(a.x,y),ImVec2(b.x,y),IM_COL32(220,230,245,40));const auto label=std::to_string(int(hz))+" Hz";draw->AddText(ImVec2(a.x+3,y-13),IM_COL32(220,230,245,220),label.c_str());}
            const auto rangeLow=std::log(r.minimumHz),rangeWidth=std::log(r.maximumHz)-rangeLow;
            auto drawRegion=[&](const SpectralRegion &region,bool draft){
                if(rangeWidth<=0 || !region.enabled || region.upperHz<r.minimumHz || region.lowerHz>r.maximumHz || region.endSeconds<=0 || region.startSeconds>=r.analyzedSeconds)return;
                const auto left=a.x+float(std::clamp(region.startSeconds/r.analyzedSeconds,0.,1.))*(b.x-a.x),right=a.x+float(std::clamp(region.endSeconds/r.analyzedSeconds,0.,1.))*(b.x-a.x);
                const auto top=b.y-float((std::log(std::clamp(region.upperHz,r.minimumHz,r.maximumHz))-rangeLow)/rangeWidth)*(b.y-a.y),bottom=b.y-float((std::log(std::clamp(region.lowerHz,r.minimumHz,r.maximumHz))-rangeLow)/rangeWidth)*(b.y-a.y);
                const auto color=region.gainDb<0?IM_COL32(255,110,90,190):IM_COL32(80,230,150,190);draw->AddRectFilled(ImVec2(left,top),ImVec2(right,bottom),color&IM_COL32(255,255,255,45));draw->AddRect(ImVec2(left,top),ImVec2(right,bottom),color,0,0,draft?2.f:1.f);
            };
            for(const auto &region:spectralRegions_)drawRegion(region,false);if(spectralRegionDragging_)drawRegion(spectralRegionDraft_,true);
            const auto seconds=std::clamp(double((ImGui::GetIO().MousePos.x-a.x)/(b.x-a.x)),0.,1.)*r.analyzedSeconds;
            const auto vertical=std::clamp(double((b.y-ImGui::GetIO().MousePos.y)/(b.y-a.y)),0.,.999999);
            const auto hz=std::exp(rangeLow+vertical*rangeWidth);
            if(ImGui::IsItemHovered()){
                const auto frame=std::min(r.times.size()-1,std::size_t(std::upper_bound(boundaries.begin(),boundaries.end(),seconds)-boundaries.begin()-1));
                const auto row=std::min(r.heatmapRows-1,unsigned(vertical*r.heatmapRows));ImGui::SetTooltip("%.6f s / %.2f Hz / %.1f dB",r.times.front()+seconds,hz,r.heatmapDb[frame*r.heatmapRows+row]);
                if(ImGui::IsMouseClicked(0)){
                    if(ImGui::GetIO().KeyShift && !busy){spectralRegionAnchor_={seconds,hz};spectralRegionDragging_=true;spectralRegionDraft_={seconds,seconds,hz,hz,-12,0,true};spectralRegionIndex_=-1;}
                    else selectSpectrumFrame(int(frame));
                }
            }
            if(spectralRegionDragging_){
                spectralRegionDraft_.startSeconds=std::min(seconds,spectralRegionAnchor_[0]);spectralRegionDraft_.endSeconds=std::max(seconds,spectralRegionAnchor_[0]);spectralRegionDraft_.lowerHz=std::min(hz,spectralRegionAnchor_[1]);spectralRegionDraft_.upperHz=std::max(hz,spectralRegionAnchor_[1]);
                if(!ImGui::IsMouseDown(0)){spectralRegionDragging_=false;spectralRegionOpen_=true;}
            }
            if(spectrumFrame_>=0){const auto frame=std::size_t(spectrumFrame_);const auto x=a.x+(b.x-a.x)*float((boundaries[frame]+boundaries[frame+1])*.5/r.analyzedSeconds);draw->AddLine(ImVec2(x,a.y),ImVec2(x,b.y),IM_COL32(220,235,245,220),2);}
            ImGui::Text("%.3f - %.3f s / %.0f - %.0f Hz",r.times.front(),r.times.front()+r.analyzedSeconds,r.minimumHz,r.maximumHz);ImGui::TextWrapped("%s",L("Shift-drag to select a time-frequency region; the heatmap shows source audio."));ImGui::EndTabItem();
        }ImGui::EndTabBar();}
        const bool spectralControls=ImGui::CollapsingHeader(L("Spectral resynthesis"));
        {const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();spectralHeaderBox_={a.x,a.y,b.x,b.y};}
        if(spectralControls){
            ImGui::BeginDisabled(busy);
            ImGui::SetNextItemWidth(100);if(ImGui::InputDouble(L("Band from / Hz"),&spectralLowerHz_))spectralRenderedStale_=true;ImGui::SameLine();
            ImGui::SetNextItemWidth(100);if(ImGui::InputDouble(L("Band to / Hz"),&spectralUpperHz_))spectralRenderedStale_=true;
            ImGui::SetNextItemWidth(100);if(ImGui::InputDouble(L("Band gain / dB"),&spectralGainDb_))spectralRenderedStale_=true;
            if(ImGui::Button(L("Resynthesize to WAV...")))try{const auto path=chooseSpectralWavFile();if(!path.empty())startSpectralRender(path);}catch(const std::exception &e){spectrumError_=e.what();}
            ImGui::SameLine();if(ImGui::Button(L("Time-frequency regions...")))spectralRegionOpen_=true;
            ImGui::EndDisabled();
            if(spectralRenderFuture_.valid()){ImGui::SameLine();if(ImGui::Button(L("Cancel resynthesis")))spectralCancel_.store(true);}
            ImGui::TextWrapped("%s",L("0 dB reconstructs the source; band edits preserve stereo phase. Source file is read again."));
        }
        if(!spectralRenderedPath_.empty()){
            if(spectralRenderedStale_)ImGui::TextWrapped("%s",L("Previous rendered audio; render again to apply edits."));
            ImGui::TextWrapped("%s",pathToUtf8(spectralRenderedPath_).c_str());
            ImGui::BeginDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || busy);
            if(ImGui::Button(L("Preview resynthesis")))previewAsset(spectralRenderedPath_,true);
            ImGui::SameLine();if(ImGui::Button(L("Import resynthesized audio")))try{importSpectralAudio();}catch(const std::exception &e){spectrumError_=e.what();}
            {const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();spectralAudioImportBox_={a.x,a.y,b.x,b.y};}
            ImGui::EndDisabled();
        }
        const auto &peaks=spectrumFrame_<0?r.peaks:r.framePeaks[std::size_t(spectrumFrame_)];
        ImGui::TextUnformatted(L(spectrumFrame_<0?"Peaks from average spectrum":"Peaks from selected STFT frame"));
        if(ImGui::BeginTable("##spectral-peaks",3,ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg|ImGuiTableFlags_ScrollY,ImVec2(0,130))){ImGui::TableSetupColumn(L("Select"));ImGui::TableSetupColumn("Hz");ImGui::TableSetupColumn("dB");ImGui::TableHeadersRow();for(std::size_t i=0;i<peaks.size();++i){ImGui::PushID(int(i));ImGui::TableNextRow();ImGui::TableNextColumn();bool chosen=spectrumSelection_[i];if(ImGui::Checkbox("##peak",&chosen))spectrumSelection_[i]=chosen;ImGui::TableNextColumn();ImGui::Text("%.6f",peaks[i].hz);ImGui::TableNextColumn();ImGui::Text("%.2f",peaks[i].db);ImGui::PopID();}ImGui::EndTable();}
        ImGui::BeginDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || busy || peaks.empty());
        if(ImGui::Button(L("Import selected peaks as notes")))try{importSpectralPeaks();}catch(const std::exception &e){spectrumError_=e.what();}
        {const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();spectrumImportBox_={a.x,a.y,b.x,b.y};}ImGui::EndDisabled();
        ImGui::SameLine();ImGui::BeginDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || busy || r.tracks.empty());
        if(ImGui::Button(L("Import tracked notes")))try{importSpectralTracks();}catch(const std::exception &e){spectrumError_=e.what();}
        {const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();spectrumTrackImportBox_={a.x,a.y,b.x,b.y};}ImGui::EndDisabled();ImGui::TextWrapped("%s",L("Peak import creates a chord; tracked import estimates timing and pitch curves"));
    }
    ImGui::End();
    spectralRegionPanel();
}
}
