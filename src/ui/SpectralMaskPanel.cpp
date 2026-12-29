// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
void AppShell::prepareSpectrogramPixels(const SpectrumResult &r){
    if(spectrogramSource_==&r)return;spectrogramSource_=&r;
    spectrogramPixels_.assign(r.times.size()*r.heatmapRows,0xff000000u);
    for(std::size_t frame=0;frame<r.times.size();++frame)for(unsigned row=0;row<r.heatmapRows;++row){
        const float intensity=std::clamp((r.heatmapDb[frame*r.heatmapRows+row]+100)/100,0.f,1.f),blend=intensity<.5f?intensity*2:(intensity-.5f)*2;
        const auto first=intensity<.5f?gui::rgba(10,15,26):gui::rgba(46,77,166),last=intensity<.5f?gui::rgba(46,77,166):gui::rgba(255,209,61);
        spectrogramPixels_[std::size_t(r.heatmapRows-1-row)*r.times.size()+frame]=gui::mix(first,last,blend);
    }
}
bool AppShell::prepareSpectralMask(){
    if(!spectrumResult_)return false;const auto &r=*spectrumResult_;
    auto matches=[&](const SpectralMaskEdit &m){return m.fingerprint==r.sourceFingerprint && m.sourceFrames==r.sourceFrames && m.sourceRate==unsigned(r.sampleRate) && m.grid.minimumHz==r.minimumHz && m.grid.maximumHz==r.maximumHz && std::abs(m.startSeconds-r.times.front())<1./r.sampleRate && std::abs(m.grid.durationSeconds-r.analyzedSeconds)<1./r.sampleRate;};
    const SpectralMaskEdit *saved=nullptr;
    if(!spectralMaskId_.empty())for(const auto &m:document_.spectralMasks)if(m.id==spectralMaskId_)saved=&m;
    if(saved && !matches(*saved))throw std::runtime_error("Saved spectral mask does not match this audio; original edit preserved");
    if(!saved)for(const auto &m:document_.spectralMasks)if(matches(m)){saved=&m;break;}
    if(!spectralMaskDragging_ && !spectralMaskSelecting_){
        if(saved){if(!spectralMaskWork_ || *spectralMaskWork_!=*saved){spectralMaskWork_=*saved;spectralMaskPixelsDirty_=true;}spectralMaskId_=saved->id;}
        else if(!spectralMaskWork_ || !matches(*spectralMaskWork_) || !spectralMaskId_.empty()){
            SpectralMaskEdit m;m.id=newId();m.asset=pathToUtf8(std::filesystem::absolute(spectrumResultPath_));m.fingerprint=r.sourceFingerprint;m.sourceFrames=r.sourceFrames;m.sourceRate=unsigned(r.sampleRate);m.fftSize=r.fftSize;m.startSeconds=r.times.front();m.grid.durationSeconds=r.analyzedSeconds;m.grid.minimumHz=r.minimumHz;m.grid.maximumHz=r.maximumHz;
            m.grid.height=512;m.grid.gain.assign(std::size_t(m.grid.width)*m.grid.height,0);
            spectralMaskWork_=std::move(m);spectralMaskId_.clear();spectralMaskPixelsDirty_=true;
        }
    }return bool(spectralMaskWork_);
}
void AppShell::commitSpectralMask(){
    if(!spectralMaskWork_)return;validateSpectralMaskEdit(*spectralMaskWork_);
    auto next=document_;auto found=std::find_if(next.spectralMasks.begin(),next.spectralMasks.end(),[&](const auto &m){return m.id==spectralMaskWork_->id;});
    if(found==next.spectralMasks.end())next.spectralMasks.push_back(*spectralMaskWork_);else *found=*spectralMaskWork_;
    validate(next);if(next!=document_){const auto before=document_;document_=std::move(next);changed(before);spectralRenderedStale_=true;spectralMaskRenderChanged_=true;}
    spectralMaskId_=spectralMaskWork_->id;spectralMaskPixelsDirty_=true;
}
void AppShell::loadSpectralMask(std::size_t index){
    const auto mask=document_.spectralMasks.at(index);spectrumPath_=pathFromUtf8(mask.asset);if(spectrumPath_.is_relative())spectrumPath_=base_/spectrumPath_;
    spectrumSettings_.startSeconds=mask.startSeconds;spectrumSettings_.durationSeconds=mask.grid.durationSeconds;spectrumSettings_.minimumHz=mask.grid.minimumHz;spectrumSettings_.maximumHz=mask.grid.maximumHz;spectrumSettings_.fftSize=mask.fftSize;spectrumSettings_.hop=mask.fftSize/4;
    spectrumOpen_=spectralMaskOpen_=true;startSpectrumAnalysis(mask.id);
}
void AppShell::finishSpectralMaskGesture() {
    spectralMaskSelecting_ = false;
    if (!spectralMaskDragging_)
        return;
    spectralMaskDragging_ = false;
    try {
        commitSpectralMask();
    } catch (const std::exception &e) {
        spectralMaskWork_ = std::move(spectralMaskGesture_);
        spectralMaskPixelsDirty_ = true;
        spectrumError_ = e.what();
    }
    spectralMaskGesture_.reset();
}
void AppShell::spectralMaskPanel(){
    if(!spectralMaskOpen_){if(spectralMaskDragging_){spectralMaskWork_=spectralMaskGesture_;spectralMaskGesture_.reset();spectralMaskDragging_=false;spectralMaskPixelsDirty_=true;}spectralMaskSelecting_=false;return;}
    auto f=dialog("spectral-mask",L("Free spectral mask"),spectralMaskOpen_,840,700);
    if(!f){endDialog("spectral-mask",f,700);return;}
    const auto &theme=g().theme();const bool busy=spectrumFuture_.valid() || spectralRenderFuture_.valid();
    if(!spectrumResult_){f->dim(L("Analyze audio first, or open a saved mask from Spectrum analysis."));endDialog("spectral-mask",f,700);return;}
    try{
        if(!prepareSpectralMask()){endDialog("spectral-mask",f,700);return;}
        auto &edit=*spectralMaskWork_;auto &mask=edit.grid;const auto &r=*spectrumResult_;
        f->dim(L("Paint edits a time/log-frequency dB grid. Erase resets only mask gain locally."));
        f->valueRow(L("Mask resolution"),std::to_string(mask.width)+" x "+std::to_string(mask.height));
        f->valueRow(L("Mask frequency range"),std::to_string(mask.minimumHz)+" - "+std::to_string(mask.maximumHz)+" Hz");
        f->pushDisabled(busy || spectralMaskDragging_ || spectralMaskSelecting_);
        f->combo(L("Mask tool"),spectralMaskTool_,{L("Paint"),L("Erase"),L("Select")});
        f->number(L("Paint / selection dB"),spectralMaskBrushDb_,-120,24,.5,"%.2f");
        f->number(L("Brush radius / pixels"),spectralMaskRadius_,3,64,1,"%.0f");f->popDisabled();
        const auto canvas=f->row(250);prepareSpectrogramPixels(r);
        if(!r.times.empty() && r.heatmapRows)g().dl().image(canvas,spectrogramPixels_.data(),int(r.times.size()),int(r.heatmapRows));
        if(spectralMaskPixelsDirty_ || spectralMaskPixels_.size()!=mask.gain.size()){
            spectralMaskPixels_.resize(mask.gain.size());
            for(unsigned y=0;y<mask.height;++y)for(unsigned x=0;x<mask.width;++x){const auto value=mask.gain[std::size_t(y)*mask.width+x];const auto alpha=unsigned(std::clamp(std::abs(double(value))/(value<0?12000:2400)*190,0.,190.));spectralMaskPixels_[std::size_t(mask.height-1-y)*mask.width+x]=value<0?gui::rgba(255,90,70,alpha):gui::rgba(70,240,150,alpha);}
            spectralMaskPixelsDirty_=false;
        }
        g().dl().image(canvas,spectralMaskPixels_.data(),int(mask.width),int(mask.height));g().dl().stroke(canvas,theme.border);
        for(unsigned tick=0;tick<=4;++tick){const auto px=canvas.x+canvas.w*tick/4;g().dl().vline(px,canvas.y,canvas.bottom(),gui::rgba(220,230,245,35));char label[24];std::snprintf(label,sizeof(label),"%.2f s",mask.durationSeconds*tick/4);g().dl().text(g().font(),std::min(px+3,canvas.right()-50),canvas.bottom()-15,label,theme.textDim,theme.smallFont);}
        for(double frequency:{100.,1000.,10000.})if(frequency>mask.minimumHz && frequency<mask.maximumHz){const auto py=canvas.bottom()-float(std::log(frequency/mask.minimumHz)/std::log(mask.maximumHz/mask.minimumHz))*canvas.h;g().dl().hline(canvas.x,canvas.right(),py,gui::rgba(220,230,245,40));g().dl().text(g().font(),canvas.x+3,py-14,std::to_string(int(frequency))+" Hz",theme.textDim,theme.smallFont);}
        const auto mouse=g().mouse();const double x=std::clamp(double((mouse.x-canvas.x)/canvas.w),0.,1.),y=std::clamp(double((canvas.bottom()-mouse.y)/canvas.h),0.,1.);
        const auto action=g().behavior(g().id("free-mask-canvas"),canvas);
        auto paint=[&](double fromX,double fromY){paintSpectralMask(mask,fromX,fromY,x,y,std::clamp(spectralMaskRadius_/canvas.w*mask.width,.1,64.),std::clamp(spectralMaskRadius_/canvas.h*mask.height,.1,64.),spectralMaskTool_==1?0:int(std::llround(spectralMaskBrushDb_*100)));spectralMaskLast_={x,y};spectralMaskPixelsDirty_=true;};
        if(action.hovered){g().setCursor(gui::Cursor::Crosshair);char text[120];std::snprintf(text,sizeof(text),"%.4f s / %.2f Hz / %.2f dB",x*mask.durationSeconds,mask.minimumHz*std::pow(mask.maximumHz/mask.minimumHz,y),spectralMaskGainDb(mask,x*mask.durationSeconds,mask.minimumHz*std::pow(mask.maximumHz/mask.minimumHz,y)));g().hint(text);}
        if(!busy && action.pressed){
            spectralMaskLast_={x,y};
            if(spectralMaskTool_==2){spectralMaskSelecting_=true;spectralMaskSelection_={x,y,x,y};spectralMaskHasSelection_=true;}
            else{spectralMaskGesture_=edit;spectralMaskDragging_=true;paint(x,y);}
        }
        if(spectralMaskDragging_){
            if(g().key(gui::Key::Escape)){spectralMaskWork_=spectralMaskGesture_;spectralMaskGesture_.reset();spectralMaskDragging_=false;spectralMaskPixelsDirty_=true;}
            else{paint(spectralMaskLast_[0],spectralMaskLast_[1]);if(!g().down(0))finishSpectralMaskGesture();}
        }
        if(spectralMaskSelecting_){spectralMaskSelection_[2]=x;spectralMaskSelection_[3]=y;if(!g().down(0))spectralMaskSelecting_=false;}
        auto &selection=spectralMaskSelection_;
        if(spectralMaskHasSelection_){const auto left=std::min(selection[0],selection[2]),right=std::max(selection[0],selection[2]),low=std::min(selection[1],selection[3]),high=std::max(selection[1],selection[3]);g().dl().stroke({canvas.x+float(left)*canvas.w,canvas.bottom()-float(high)*canvas.h,float(right-left)*canvas.w,float(high-low)*canvas.h},theme.accent,2);}
        f->dim(L("One stroke is one project undo step. Blue is source audio; red attenuates, green boosts."));
        f->pushDisabled(busy || spectralMaskDragging_ || spectralMaskSelecting_);
        f->pushDisabled(!spectralMaskHasSelection_);
        double from=std::min(selection[0],selection[2])*mask.durationSeconds,to=std::max(selection[0],selection[2])*mask.durationSeconds;
        double low=mask.minimumHz*std::pow(mask.maximumHz/mask.minimumHz,std::min(selection[1],selection[3])),high=mask.minimumHz*std::pow(mask.maximumHz/mask.minimumHz,std::max(selection[1],selection[3]));
        bool change=f->number(L("Selection from / s"),from,0,mask.durationSeconds,.01,"%.4f");change=f->number(L("Selection to / s"),to,0,mask.durationSeconds,.01,"%.4f")||change;
        change=f->number(L("Selection low / Hz"),low,mask.minimumHz,mask.maximumHz,1,"%.2f")||change;change=f->number(L("Selection high / Hz"),high,mask.minimumHz,mask.maximumHz,1,"%.2f")||change;
        if(change){selection={from/mask.durationSeconds,std::log(low/mask.minimumHz)/std::log(mask.maximumHz/mask.minimumHz),to/mask.durationSeconds,std::log(high/mask.minimumHz)/std::log(mask.maximumHz/mask.minimumHz)};}
        auto cells=[&]{return std::array<unsigned,4>{std::min(mask.width-1,unsigned(std::floor(std::min(selection[0],selection[2])*mask.width))),std::min(mask.height-1,unsigned(std::floor(std::min(selection[1],selection[3])*mask.height))),std::max(1u,std::min(mask.width,unsigned(std::ceil(std::max(selection[0],selection[2])*mask.width)))),std::max(1u,std::min(mask.height,unsigned(std::ceil(std::max(selection[1],selection[3])*mask.height))))};};
        if(f->button(L("Fill selection"))){auto c=cells();c[2]=std::max(c[2],c[0]+1);c[3]=std::max(c[3],c[1]+1);fillSpectralMask(mask,c[0],c[1],c[2],c[3],int(std::llround(spectralMaskBrushDb_*100)));commitSpectralMask();}f->sameLine();
        if(f->button(L("Erase selection"))){auto c=cells();c[2]=std::max(c[2],c[0]+1);c[3]=std::max(c[3],c[1]+1);fillSpectralMask(mask,c[0],c[1],c[2],c[3],0);commitSpectralMask();}
        f->number(L("Move time / s"),spectralMaskMoveSeconds_,-600,600,.01,"%.4f");
        bool invalidPitch=false;
        pitchOffsetField(*f,"Move pitch",spectralMaskMoveCents_,-9600,9600,10,"%.1f","¢",0.,&invalidPitch);
        f->pushDisabled(invalidPitch);
        if(f->button(L("Move mask selection"))){auto c=cells();c[2]=std::max(c[2],c[0]+1);c[3]=std::max(c[3],c[1]+1);const auto rawX=spectralMaskMoveSeconds_/mask.durationSeconds*mask.width,rawY=spectralMaskMoveCents_/1200*std::log(2.)/std::log(mask.maximumHz/mask.minimumHz)*mask.height;if(!std::isfinite(rawX) || !std::isfinite(rawY) || std::abs(rawX)>mask.width || std::abs(rawY)>mask.height)throw std::runtime_error("Moved spectral selection is outside mask");const auto dx=int(std::llround(rawX)),dy=int(std::llround(rawY));moveSpectralMask(mask,c[0],c[1],c[2],c[3],dx,dy);for(unsigned i:{0u,2u})selection[i]+=double(dx)/mask.width;for(unsigned i:{1u,3u})selection[i]+=double(dy)/mask.height;commitSpectralMask();}
        f->popDisabled();
        f->popDisabled();
        if(f->button(L("Undo"))){restoreHistory(false);spectralMaskWork_.reset();g().requestRedraw(0);endDialog("spectral-mask",f,700);return;}f->sameLine();
        if(f->button(L("Redo"))){restoreHistory(true);spectralMaskWork_.reset();g().requestRedraw(0);endDialog("spectral-mask",f,700);return;}f->sameLine();
        if(f->button(L("Clear whole mask"))){std::fill(mask.gain.begin(),mask.gain.end(),0);commitSpectralMask();}
        f->separator();
        if(f->button(L("Preview mask"),gui::ButtonStyle::Accent)){const auto directory=storageDirectory(StorageLocation::Media)/"spectral-previews";std::filesystem::create_directories(directory);spectralMaskPreviewPending_=true;try{startSpectralRender(directory/(newId()+".wav"));}catch(...){spectralMaskPreviewPending_=false;throw;}}f->sameLine();
        if(f->button(L("Export mask WAV...")))requestFile(FileDialogKind::SpectralWav,[this](const std::filesystem::path &path){spectralMaskPreviewPending_=false;try{startSpectralRender(path);}catch(const std::exception &e){spectrumError_=e.what();}});
        f->sameLine();if(f->button(L("Save project...")))saveProjectAs();f->popDisabled();
        if(busy){f->text(L("Resynthesizing in background..."),theme.accent);if(f->button(L("Cancel mask render")))spectralCancel_=true;}
        if(spectralRenderedStale_ && !spectralRenderedPath_.empty())f->warning(L("Previous rendered audio; render again to apply edits."));
        f->dim(L("Masks are saved in the project. Source audio is referenced; Collect resources copies it."));
    }catch(const std::exception &e){spectrumError_=e.what();}
    if(!spectrumError_.empty())f->warning(L(spectrumError_.c_str()));
    if(spectralMaskPixelsDirty_)g().requestRedraw(0);
    endDialog("spectral-mask",f,700);
}
}
