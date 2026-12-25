// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "analysis/Oscilloscope.h"
#include "platform/FileDialogs.h"
#include "core/Paths.h"
#include <cstdio>
#include <algorithm>
#include <cmath>
namespace cw {
void AppShell::oscilloscopePanel() {
    if (!oscilloscopeOpen_ && !scopeDisplay_) return;
    auto form = dialog("oscilloscope", L("Oscilloscope"), oscilloscopeOpen_, 720, 438);
    const bool pattern = rollPreview_.has_value() || (!playing_ && patternTransport_);
    const bool preview = !playing_ && !rollPreview_ && !assetPreview_ && (enginePreviewing_ || auditioning_);
    const bool useAudition = preview ? !enginePreviewing_ : pattern;
    auto *source = useAudition ? auditionDevice_.get() : device_.get();
    auto *tap = source ? &source->outputTap() : (!useAudition ? headlessOutput_.get() : nullptr);
    if (oscilloscopeOpen_ && !scopeDisplay_) scopeDisplay_ = std::make_unique<ScopeDisplay>();
    if (!oscilloscopeOpen_) scopeDisplay_.reset();
    const bool running = preview || (pattern ? (rollPreview_ && auditioning_) : playing_);
    const bool capture = scopeDisplay_ && running && !scopeDisplay_->frozen;
    // A piano-roll click can use the SONG receiver even with PAT selected.
    // Start a fresh tap epoch when two sources share the same audio device.
    if (scopeDisplay_ && !scopeDisplay_->frozen) {
        auto &view = *scopeDisplay_;
        if (view.pattern != pattern || view.preview != preview || (capture && !view.capturing)) {
            view.frames = 0;
            view.pattern = pattern;
            view.preview = preview;
            if (tap) tap->select(33, MixerTapPoint::Eq);
        }
    }
    if (scopeDisplay_) scopeDisplay_->capturing = capture;
    if (auditionDevice_) auditionDevice_->outputTap().select(capture && useAudition ? 0 : 33, MixerTapPoint::Eq);
    if (device_) device_->outputTap().select(capture && !useAudition ? 0 : 33, MixerTapPoint::Eq);
    if (headlessOutput_) headlessOutput_->select(capture && !useAudition ? 0 : 33, MixerTapPoint::Eq);
    if (!form || !scopeDisplay_) {
        endDialog("oscilloscope", form, 438);
        return;
    }
    auto &view = *scopeDisplay_;
    if (capture && tap) {
        unsigned count = 0;
        if (tap->read(view.pending, &count)) {
            view.frames = count;
            view.rate = source ? source->sampleRate() : 48000.;
            std::copy_n(view.pending.end() - 2 * count, 2 * count, view.samples.begin());
        }
        g().requestRedraw(1. / 30.);
    }

    const auto &theme = g().theme();
    auto &draw = g().dl();
    auto header = form->row(24);
    const auto freeze = header.takeRight(88);
    header = header.cutRight(96);
    if (g().button(view.frozen ? L("Unfreeze") : L("Freeze"), freeze,
                   view.frozen ? gui::ButtonStyle::Accent : gui::ButtonStyle::Normal, view.frames > 0))
        view.frozen = !view.frozen;
    if(guide_.open && guide_.wanted=="scope" && !guide_.observed && view.frames &&
       g().isWindowFront("oscilloscope")){
        guide_.avoid=g().windowContent();
        if(guide_.armed && !view.frozen)guide_.observed=true;
        else {
            guide_.armed=view.frozen;
            guideMark("scope",freeze);
            guide_.prompt=view.frozen?"The waveform is held. Click Unfreeze to follow the audio again.":
                "Try L, R and L + R, then click Freeze to hold a waveform. The music keeps playing.";
        }
    }
    const float group = std::min(198.f, header.w * .62f);
    const char *channels[] = {"L + R", "L", "R"};
    for (int i = 0; i < 3; ++i) {
        const auto button = header.cutLeft(header.w - group + i * group / 3).takeLeft(group / 3 - 1);
        if (g().button(channels[i], button, view.channel == i ? gui::ButtonStyle::Accent : gui::ButtonStyle::Normal))
            view.channel = i;
    }
    char text[160];
    const auto mode = view.preview ? L("Preview") : view.pattern ? "PAT" : "SONG";
    if (view.frames) std::snprintf(text, sizeof(text), "%s   /   %.0f Hz", mode, view.rate);
    else std::snprintf(text, sizeof(text), "%s", mode);
    std::string caption = text;
    if (view.frames && !capture && !view.frozen) caption += std::string("   /   ") + L("Hold");
    g().label(header.cutRight(group + 6), caption, theme.textBright);

    auto settings = form->row(24);
    const float half = (settings.w - 8) * .5f;
    auto frequency = settings.takeLeft(half);
    auto time = settings.takeRight(half);
    const float unit = std::min(28.f, half * .25f);
    g().label(frequency.takeRight(unit), "Hz", theme.textDim, theme.smallFont, gui::Align::Center);
    g().label(time.takeRight(unit), "ms", theme.textDim, theme.smallFont, gui::Align::Center);
    g().number("scope-frequency", frequency.cutRight(unit), view.frequency, 20, 10000, 1, "%.4f");
    double ms = 1000 / view.frequency;
    if (g().number("scope-time", time.cutRight(unit), ms, .1, 50, .1, "%.5f")) view.frequency = 1000 / ms;

    const auto *note = selectedNote();
    const double noteHz = note ? note->pitch.hz(document_.referenceHz) : 0;
    const auto options = form->row(23);
    const bool narrow = options.w < 460;
    const auto reference = narrow ? options : options.takeRight(174);
    if (g().button(L("Selected note / 4"), reference, gui::ButtonStyle::Normal, noteHz >= 80 && noteHz <= 40000))
        view.frequency = noteHz / 4;
    const auto toggles = narrow ? form->row(23) : options.cutRight(182);
    g().checkbox(L("Overlay next cycle"), toggles.takeLeft(toggles.w * .59f), view.overlay);
    g().checkbox(L("Auto gain"), toggles.takeRight(toggles.w * .41f), view.autoGain);

    const OscilloscopeTrace trace(std::span<const float>(view.samples.data(), 2 * view.frames),
                                  view.rate, view.frequency, view.channel);
    const auto plot = form->row(std::max(148.f, g().windowContent().h - (narrow ? 238.f : 208.f)));
    const auto background = gui::rgba(17, 24, 32);
    const auto mainColor = gui::rgba(91, 229, 201);
    const auto nextColor = gui::rgba(255, 184, 96);
    draw.fill(plot, background);
    draw.pushClip(plot);
    for (int i = 1; i < 10; ++i)
        draw.vline(plot.x + plot.w * i / 10, plot.y, plot.bottom(), gui::rgba(42, 54, 65));
    for (int i = 1; i < 8; ++i)
        draw.hline(plot.x, plot.right(), plot.y + plot.h * i / 8, i == 4 ? gui::rgba(85, 105, 119) : gui::rgba(42, 54, 65));
    const bool signal = trace.ready() && trace.peak > 1.e-7;
    if (signal) {
        const double gain = view.autoGain ? .9 / trace.peak : 1.;
        const int width = std::max(2, int(plot.w));
        std::vector<gui::Vec2> points(width + 1);
        for (int cycle = view.overlay ? 1 : 0; cycle >= 0; --cycle) {
            for (int x = 0; x <= width; ++x) {
                const double phase = double(x) / width;
                const auto level = std::clamp(gain * trace.sample(cycle + phase), -1., 1.);
                points[x] = {plot.x + float(phase) * plot.w, plot.cy() - float(level) * plot.h * .5f};
            }
            draw.polyline(points.data(), points.size(), cycle ? nextColor : mainColor, 1.6f);
        }
    } else {
        g().label(plot, trace.ready() ? L("Silence") : L("Waiting for playback"), gui::rgba(196, 210, 220),
                  theme.fontSize, gui::Align::Center);
    }
    draw.popClip();
    draw.stroke(plot, theme.border);
    const auto axis = form->row(16);
    g().label(axis, "0 ms", theme.textDim, theme.smallFont);
    std::snprintf(text, sizeof(text), "%.4f ms", 1000 / view.frequency);
    g().label(axis, text, theme.textDim, theme.smallFont, gui::Align::Right);
    if (signal) {
        std::snprintf(text, sizeof(text), "%s  %.1f dBFS     %s  %.2f%%", L("Peak level"),
                      20 * std::log10(trace.peak), L("Cycle error"), trace.errorPercent);
        g().label(form->row(20), text, theme.textBright);
    }
    form->wrapped(L("For a 4:5:6 triad, select its root and use / 4. Green and orange show consecutive cycles. Effects and envelopes can change the waveform."), theme.textDim);
    endDialog("oscilloscope", form, 438);
}

void AppShell::startSpectrumAnalysis(const std::string &maskId){
    if(spectrumFuture_.valid() || spectralRenderFuture_.valid())return;
    spectralMaskId_=maskId;spectralMaskWork_.reset();spectralMaskGesture_.reset();spectralMaskDragging_=spectralMaskSelecting_=false;spectralMaskHasSelection_=false;spectralMaskPixelsDirty_=true;
    const auto path=spectrumPath_;const auto settings=spectrumSettings_;spectrumError_.clear();spectrumResult_.reset();spectrumSelection_.clear();spectrumFrame_=-1;spectrumSelectionFrame_=-2;spectrumResultPath_=path;
    spectralRegions_.clear();spectralRegionUndo_.clear();spectralRegionRedo_.clear();spectralRegionIndex_=-1;spectralRegionDragging_=false;spectralRenderedPath_.clear();
    spectralCancel_.store(false);
    spectrumFuture_=std::async(std::launch::async,[path,settings,cancel=&spectralCancel_]{return analyzeSpectrum(path,settings,cancel);});
}
void AppShell::selectSpectrumFrame(int frame){
    if(!spectrumResult_)return;frame=std::clamp(frame,-1,int(spectrumResult_->times.size())-1);spectrumFrame_=frame;
    if(spectrumSelectionFrame_!=frame){const auto &peaks=frame<0?spectrumResult_->peaks:spectrumResult_->framePeaks[std::size_t(frame)];spectrumSelection_.assign(peaks.size(),true);spectrumSelectionFrame_=frame;}
}
void AppShell::importSpectralPeaks(){
    if(document_.channels.empty())return;
    if(!spectrumResult_ || spectrumFuture_.valid())return;
    if(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error("Finish recording or export before importing spectral notes");
    selectSpectrumFrame(spectrumFrame_);const auto &source=spectrumFrame_<0?spectrumResult_->peaks:spectrumResult_->framePeaks[std::size_t(spectrumFrame_)];
    std::vector<SpectralPeak> peaks;for(std::size_t i=0;i<source.size();++i)if(i<spectrumSelection_.size() && spectrumSelection_[i])peaks.push_back(source[i]);
    if(peaks.empty())return;
    commitSpectralNotes(spectralPeakNotes(peaks,document_.channels[channelIndex_].id),L("Spectral peaks"));
}
void AppShell::commitSpectralNotes(std::vector<Note> notes,std::string name){
    if(notes.empty())return;if(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error("Finish recording or export before importing spectral notes");
    stop();auto before=document_;auto next=document_;Pattern pattern;pattern.id=newId();pattern.name=std::move(name);pattern.notes=std::move(notes);pattern.arrangementOnly=true;
    Clip clip;clip.id=newId();clip.patternId=pattern.id;clip.channelId=next.channels[channelIndex_].id;clip.start=Beat::fromDouble(std::max(0.,seekBeat_));double length=1./480;for(const auto &note:pattern.notes)length=std::max(length,note.start.value()+note.duration.value());clip.length=Beat::fromDouble(length);clip.row=int(channelIndex_);
    next.patterns.push_back(std::move(pattern));next.clips.push_back(clip);validate(next);document_=std::move(next);patternIndex_=document_.patterns.size()-1;clipSelection_=clip.id;selected_=document_.patterns.back().notes.front().id;noteSelection_.clear();for(const auto &note:document_.patterns.back().notes)noteSelection_.insert(note.id);changed(std::move(before));status_=L("Spectral notes imported without pitch quantization");
}
void AppShell::importSpectralTracks(){
    if(document_.channels.empty())return;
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
    if(prepareSpectralMask())settings.mask=*spectralMaskWork_;
    spectralMaskRenderChanged_=false;
    spectralCancel_.store(false);spectrumError_.clear();spectralRenderedPath_.clear();
    spectralRenderFuture_=std::async(std::launch::async,[input,output,settings=std::move(settings),cancel=&spectralCancel_]{
        resynthesizeSpectrumToWav(input,output,settings,cancel);
        return output;
    });
}
void AppShell::importSpectralAudio(){
    if(spectralRenderedPath_.empty() || spectralRenderFuture_.valid())return;
    if(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error("Finish recording or export before importing spectral notes");
    importAudioClip(spectralRenderedPath_,std::max(0.,seekBeat_),int(channelIndex_));
}

void AppShell::spectrumPanel(){
    using gui::Rect;
    using gui::Vec2;
    if(spectrumFuture_.valid() && spectrumFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){try{spectrumResult_=spectrumFuture_.get();spectrumSelection_.assign(spectrumResult_->peaks.size(),true);spectrogramSource_=nullptr;}catch(const std::exception &e){spectrumError_=e.what();}}
    if(spectralRenderFuture_.valid() && spectralRenderFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){const bool preview=spectralMaskPreviewPending_;spectralMaskPreviewPending_=false;try{spectralRenderedPath_=spectralRenderFuture_.get();spectralRenderedStale_=spectralMaskRenderChanged_;if(preview && !spectralRenderedStale_)previewAsset(spectralRenderedPath_);}catch(const std::exception &e){spectrumError_=e.what();}}
    {
        auto regions=dialog("spectral-regions",L("Time-frequency regions"),spectralRegionOpen_,560);
        if(regions)spectralRegionPanel(*regions);
        endDialog("spectral-regions",regions);
    }
    spectralMaskPanel();
    // Keep the main menu reachable on shorter workspaces. The spectrum form
    // already scrolls, so its initial height need not fill the whole window.
    const float spectrumHeight=std::clamp(g().height()-48.f,120.f,720.f);
    auto f=dialog("spectrum",L("Spectrum analysis"),spectrumOpen_,700,spectrumHeight);
    if(!f){endDialog("spectrum",f,720);return;}
    f->stretchNumericFields();
    const auto &t=g().theme();
    auto &dl=g().dl();
    const bool busy=spectrumFuture_.valid() || spectralRenderFuture_.valid();
    const bool lesson=guide_.open && guide_.wanted=="spectrum" && !guide_.observed && g().isWindowFront("spectrum");
    if(lesson){
        guide_.avoid=g().windowContent();
        if(guide_.armed && !busy){
            guide_.observed=spectrumResult_.has_value() && spectrumResultPath_==spectrumPath_;
            guide_.armed=false;
        }
        if(busy)guide_.prompt="Analyzing in background...";
    }
    f->pushDisabled(busy);
    if(f->button(L("Choose audio for analysis")))requestFile(FileDialogKind::AudioFile,[this](const std::filesystem::path &path){spectrumPath_=path;});
    if(lesson && !busy && spectrumPath_.empty()){
        guideMark("spectrum",f->lastRect());
        if(guide_.layer)guide_.prompt="Click Choose audio for analysis. Use Practice WAV if you have no recording yet.";
    }
    f->sameLine();
    if(f->button(L("Use current sample"),gui::ButtonStyle::Normal) && !document_.channels.empty() && document_.channels[channelIndex_].kind=="sampler")spectrumPath_=sf2Path();
    f->wrapped(spectrumPath_.empty()?std::string(L("No audio selected")):pathToUtf8(spectrumPath_),t.textDim);
    f->number(L("Analysis start / seconds"),spectrumSettings_.startSeconds,0,1e6,.1,"%.3f","s");
    f->number(L("Analysis duration / seconds"),spectrumSettings_.durationSeconds,0,1e6,.1,"%.3f","s");
    f->number(L("Analysis low / Hz"),spectrumSettings_.minimumHz,1,384000,1,"%.2f");
    f->number(L("Analysis high / Hz"),spectrumSettings_.maximumHz,1,384000,1,"%.2f");
    {
        int selected=0;for(int i=0;i<6;++i)if(spectrumSettings_.fftSize==(2048u<<i))selected=i;
        if(f->combo("FFT",selected,{"2048","4096","8192","16384","32768","65536"})){spectrumSettings_.fftSize=2048u<<selected;spectrumSettings_.hop=spectrumSettings_.fftSize/4;}
    }
    f->number(L("Peak threshold / dB"),spectrumSettings_.thresholdDb,-200,0,1,"%.1f");
    f->number(L("Track match / cents"),spectrumSettings_.tracking.toleranceCents,0,1200,1,"%.1f");
    f->pushDisabled(spectrumPath_.empty());
    if(f->button(L("Analyze spectrum"),gui::ButtonStyle::Accent))try{
        startSpectrumAnalysis();
        if(lesson)guide_.armed=spectrumFuture_.valid();
    }catch(const std::exception &e){spectrumError_=e.what();}
    if(lesson && !busy && !spectrumPath_.empty() && !guide_.observed){
        guideMark("spectrum",f->lastRect());
        if(guide_.layer)guide_.prompt="Check the filename above, then click Analyze spectrum. The audio file is not changed.";
    }
    f->popDisabled();
    f->popDisabled();
    if(busy)f->text(L(spectralRenderFuture_.valid()?"Resynthesizing in background...":"Analyzing in background..."),t.accent);
    if(spectrumFuture_.valid()){f->sameLine();if(f->button(L("Cancel")))spectralCancel_.store(true);}
    if(!spectrumError_.empty())f->text(L(spectrumError_.c_str()),t.red);
    if(spectrumResult_){
        const auto &r=*spectrumResult_;
        const auto bins=r.averageDb.size();
        const auto low=std::max(20.,spectrumSettings_.minimumHz),high=std::min(spectrumSettings_.maximumHz,r.sampleRate*.5);
        char text[192];
        f->separator();
        f->valueRow(L("Analyzed audio"),pathToUtf8(spectrumResultPath_.filename()));
        std::snprintf(text,sizeof(text),"%zu | %s: %.3f Hz | %s: %zu",r.times.size(),L("Bin width"),double(r.sampleRate)/r.fftSize,L("Tracked notes"),r.tracks.size());
        f->valueRow(L("STFT windows"),text);
        if(r.truncated)f->warning(L("Analysis window limit reached; shorten range or increase FFT size"));
        {
            int frame=spectrumFrame_;
            if(f->integer(L("STFT frame (-1 = average)"),frame,-1,std::max(-1,int(r.times.size())-1)))spectrumFrame_=frame;
        }
        selectSpectrumFrame(spectrumFrame_);
        if(spectrumFrame_>=0){std::snprintf(text,sizeof(text),"%.6f s",r.times[std::size_t(spectrumFrame_)]);f->valueRow(L("Window start"),text);}
        const auto *values=spectrumFrame_<0?r.averageDb.data():r.stftDb.data()+std::size_t(spectrumFrame_)*bins;
        {
            const std::string_view tabs[]={L("Spectrum"),L("Spectrogram")};
            spectrumTab_=g().segmented("spectrum-tab",f->row(24),tabs,spectrumTab_);
        }
        if(spectrumTab_==0){
            if(high>low){
                const Rect graph=f->row(180);
                dl.fill(graph,t.lcd);dl.stroke(graph,t.border);
                for(int db=-100;db<=0;db+=20)dl.hline(graph.x,graph.right(),std::floor(graph.bottom()-graph.h*float(db+100)/100),t.lcdGhost);
                for(double hz:{20.,50.,100.,200.,500.,1000.,2000.,5000.,10000.,20000.})if(hz>=low && hz<=high){
                    const float x=graph.x+float(std::log(hz/low)/std::log(high/low))*graph.w;
                    dl.vline(std::floor(x),graph.y,graph.bottom(),t.lcdGhost);
                    dl.text(g().font(),std::min(x+2,graph.right()-34),graph.bottom()-14,std::to_string(int(hz)),t.lcdLabel,t.smallFont);
                }
                std::vector<Vec2> points(512);
                for(int x=0;x<512;++x){
                    const auto hz=low*std::pow(high/low,double(x)/511);
                    const auto bin=std::min(bins-1,std::size_t(hz*r.fftSize/r.sampleRate));
                    points[std::size_t(x)]={graph.x+graph.w*float(x)/511,graph.bottom()-graph.h*float((std::clamp(values[bin],-100.f,0.f)+100)/100)};
                }
                dl.pushClip(graph);dl.polyline(points.data(),points.size(),t.lcdText,1.5f);dl.popClip();
                std::snprintf(text,sizeof(text),"%.0f - %.0f Hz / -100 - 0 dB",low,high);
                f->dim(text);
            }
        }else{
            const Rect canvas=f->row(200);
            prepareSpectrogramPixels(r);
            if(!r.times.empty() && r.heatmapRows)dl.image(canvas,spectrogramPixels_.data(),int(r.times.size()),int(r.heatmapRows));
            dl.stroke(canvas,t.border);
            const auto rangeLow=std::log(r.minimumHz),rangeWidth=std::log(r.maximumHz)-rangeLow;
            if(rangeWidth>0)for(double hz:{100.,1000.,10000.})if(hz>=r.minimumHz && hz<=r.maximumHz){
                const float y=canvas.bottom()-float((std::log(hz)-rangeLow)/rangeWidth)*canvas.h;
                dl.hline(canvas.x,canvas.right(),y,gui::rgba(220,230,245,40));
                dl.text(g().font(),canvas.x+3,y-13,std::to_string(int(hz))+" Hz",gui::rgba(220,230,245,220),t.smallFont);
            }
            auto drawRegion=[&](const SpectralRegion &region,bool draft){
                if(rangeWidth<=0 || !region.enabled || region.upperHz<r.minimumHz || region.lowerHz>r.maximumHz || region.endSeconds<=0 || region.startSeconds>=r.analyzedSeconds)return;
                const float left=canvas.x+float(std::clamp(region.startSeconds/r.analyzedSeconds,0.,1.))*canvas.w,right=canvas.x+float(std::clamp(region.endSeconds/r.analyzedSeconds,0.,1.))*canvas.w;
                const float top=canvas.bottom()-float((std::log(std::clamp(region.upperHz,r.minimumHz,r.maximumHz))-rangeLow)/rangeWidth)*canvas.h;
                const float bottom=canvas.bottom()-float((std::log(std::clamp(region.lowerHz,r.minimumHz,r.maximumHz))-rangeLow)/rangeWidth)*canvas.h;
                const gui::Rgba color=region.gainDb<0?gui::rgba(255,110,90,190):gui::rgba(80,230,150,190);
                const Rect box{left,top,right-left,bottom-top};
                dl.fill(box,gui::withAlpha(color,.18f));dl.stroke(box,color,draft?2.f:1.f);
            };
            for(const auto &region:spectralRegions_)drawRegion(region,false);
            if(spectralRegionDragging_)drawRegion(spectralRegionDraft_,true);
            const auto mouse=g().mouse();
            const double seconds=std::clamp(double((mouse.x-canvas.x)/canvas.w),0.,1.)*r.analyzedSeconds;
            const double vertical=std::clamp(double((canvas.bottom()-mouse.y)/canvas.h),0.,.999999);
            const double hz=std::exp(rangeLow+vertical*rangeWidth);
            const auto press=g().behavior(g().id("spectrogram"),canvas);
            if(press.hovered && !r.times.empty()){
                const auto frame=std::min(r.times.size()-1,std::size_t(seconds/r.analyzedSeconds*double(r.times.size())));
                const auto row=std::min(r.heatmapRows-1,unsigned(vertical*r.heatmapRows));
                std::snprintf(text,sizeof(text),"%.6f s / %.2f Hz / %.1f dB",r.times.front()+seconds,hz,r.heatmapDb[frame*r.heatmapRows+row]);
                g().hint(text);
                g().setCursor(gui::Cursor::Crosshair);
                if(press.pressed){
                    if(g().shift() && !busy){spectralRegionAnchor_={seconds,hz};spectralRegionDragging_=true;spectralRegionDraft_={seconds,seconds,hz,hz,-12,0,true};spectralRegionIndex_=-1;}
                    else selectSpectrumFrame(int(frame));
                }
            }
            if(spectralRegionDragging_){
                spectralRegionDraft_.startSeconds=std::min(seconds,spectralRegionAnchor_[0]);spectralRegionDraft_.endSeconds=std::max(seconds,spectralRegionAnchor_[0]);
                spectralRegionDraft_.lowerHz=std::min(hz,spectralRegionAnchor_[1]);spectralRegionDraft_.upperHz=std::max(hz,spectralRegionAnchor_[1]);
                if(!g().down(0)){spectralRegionDragging_=false;spectralRegionOpen_=true;}
            }
            if(spectrumFrame_>=0 && !r.times.empty()){
                const float x=canvas.x+canvas.w*(float(spectrumFrame_)+.5f)/float(r.times.size());
                dl.vline(x,canvas.y,canvas.bottom(),gui::rgba(220,235,245,220),2);
            }
            std::snprintf(text,sizeof(text),"%.3f - %.3f s / %.0f - %.0f Hz",r.times.empty()?0.:r.times.front(),(r.times.empty()?0.:r.times.front())+r.analyzedSeconds,r.minimumHz,r.maximumHz);
            f->dim(text);
            f->dim(L("Shift-drag to select a time-frequency region; the heatmap shows source audio."));
        }
        if(f->button(L("Free spectral mask...")))spectralMaskOpen_=true;
        f->heading(L("Spectral resynthesis"));
        f->pushDisabled(busy);
        if(f->number(L("Band from / Hz"),spectralLowerHz_,0,1e6,1,"%.1f"))spectralRenderedStale_=true;
        if(f->number(L("Band to / Hz"),spectralUpperHz_,0,1e6,1,"%.1f"))spectralRenderedStale_=true;
        if(f->number(L("Band gain / dB"),spectralGainDb_,-120,24,.1,"%.2f"))spectralRenderedStale_=true;
        if(f->button(L("Resynthesize to WAV...")))requestFile(FileDialogKind::SpectralWav,[this](const std::filesystem::path &path){try{startSpectralRender(path);}catch(const std::exception &e){spectrumError_=e.what();}});
        f->sameLine();
        if(f->button(L("Time-frequency regions...")))spectralRegionOpen_=true;
        f->popDisabled();
        if(spectralRenderFuture_.valid()){f->sameLine();if(f->button(L("Cancel resynthesis")))spectralCancel_.store(true);}
        f->dim(L("0 dB reconstructs the source; band edits preserve stereo phase. Source file is read again."));
        if(!spectralRenderedPath_.empty()){
            if(spectralRenderedStale_)f->warning(L("Previous rendered audio; render again to apply edits."));
            f->wrapped(pathToUtf8(spectralRenderedPath_),t.textDim);
            f->pushDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || busy);
            if(f->button(L("Preview resynthesis")))previewAsset(spectralRenderedPath_);
            f->sameLine();
            if(f->button(L("Import resynthesized audio")))try{importSpectralAudio();}catch(const std::exception &e){spectrumError_=e.what();}
            f->popDisabled();
        }
        const auto &peaks=spectrumFrame_<0?r.peaks:r.framePeaks[std::size_t(spectrumFrame_)];
        f->heading(L(spectrumFrame_<0?"Peaks from average spectrum":"Peaks from selected STFT frame"));
        if(spectrumSelection_.size()<peaks.size())spectrumSelection_.resize(peaks.size(),true);
        for(std::size_t i=0;i<peaks.size() && i<256;++i){
            gui::Gui::Scope scope(g(),std::uint64_t(i));
            const Rect row=f->row(20);
            bool chosen=spectrumSelection_[i];
            if(g().checkbox("##peak",{row.x,row.y,22,20},chosen))spectrumSelection_[i]=chosen;
            std::snprintf(text,sizeof(text),"%.6f Hz",peaks[i].hz);g().label({row.x+28,row.y,160,20},text,t.text,t.smallFont);
            std::snprintf(text,sizeof(text),"%.2f dB",peaks[i].db);g().label({row.x+200,row.y,100,20},text,t.textDim,t.smallFont);
        }
        f->pushDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || busy || peaks.empty());
        if(f->button(L("Import selected peaks as notes")))try{importSpectralPeaks();}catch(const std::exception &e){spectrumError_=e.what();}
        f->popDisabled();
        f->sameLine();
        f->pushDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || busy || r.tracks.empty());
        if(f->button(L("Import tracked notes")))try{importSpectralTracks();}catch(const std::exception &e){spectrumError_=e.what();}
        f->popDisabled();
        f->dim(L("Peak import creates a chord; tracked import estimates timing and pitch curves"));
        f->separator();f->heading(L("Fundamental and harmonic groups"));
        const auto &families=spectrumFrame_<0?r.harmonics:r.frameHarmonics.at(std::size_t(spectrumFrame_));
        std::snprintf(text,sizeof(text),"%zu | %s: %.1f dB | %s: %zu",families.groups.size(),L("Estimated noise floor"),families.noiseFloorDb,L("Unassigned peaks"),families.residual.size());
        f->valueRow(L("Detected groups"),text);
        for(const auto &group:families.groups){
            std::snprintf(text,sizeof(text),"%.6f Hz | %s | %s",group.hz,L(group.confirmed?"Harmonic support":"Isolated peak"),L(group.observedFundamental?"Fundamental observed":"Missing fundamental inferred"));
            f->text(text,group.confirmed?t.accent:t.textDim);
            std::string members;
            for(const auto &partial:group.partials){char item[80];std::snprintf(item,sizeof(item),L("%s%u: %.3f Hz (%+.2f cents)"),members.empty()?"":"; ",partial.number,peaks.at(partial.peak).hz,partial.errorCents);members+=item;}
            f->wrapped(members,t.textDim);
        }
        f->pushDisabled(busy || recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || families.groups.empty());
        if(f->button(L("Import detected fundamentals")))try{
            std::vector<SpectralPeak> roots;for(const auto &group:families.groups){double level=-180;for(const auto &partial:group.partials)level=std::max(level,peaks.at(partial.peak).db);roots.push_back({group.hz,level});}
            if(!document_.channels.empty()) commitSpectralNotes(spectralPeakNotes(roots,document_.channels[channelIndex_].id),L("Detected fundamentals"));
        }catch(const std::exception &e){spectrumError_=e.what();}
        f->popDisabled();
        f->dim(L("Harmonic groups explain peaks, not separated audio sources. Shared harmonics, octaves and short/noisy frames can be ambiguous."));
        f->valueRow(L("Fundamental tracks"),std::to_string(r.fundamentalTracks.size()));
        f->pushDisabled(busy || recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || r.fundamentalTracks.empty());
        if(f->button(L("Import fundamental tracks")) && !document_.channels.empty())try{commitSpectralNotes(spectralTrackNotes(r.fundamentalTracks,document_.channels[channelIndex_].id,TempoMap(document_),std::max(0.,seekBeat_)),L("Fundamental tracks"));}catch(const std::exception &e){spectrumError_=e.what();}
        f->popDisabled();
    }
    f->separator();f->heading(L("Harmonic analysis settings"));f->pushDisabled(busy);
    auto &harmonics=spectrumSettings_.harmonics;
    f->checkbox(L("Predict pitch motion"),spectrumSettings_.tracking.predictMotion);
    f->checkbox(L("Correct opening octave"),spectrumSettings_.tracking.correctInitialOctave);
    f->dim(L("Opening octave correction uses later evidence for short inferred attacks; disable it for intentional missing-root octave changes."));
    int gap=int(spectrumSettings_.tracking.maxGapFrames),minimum=int(spectrumSettings_.tracking.minFrames);
    if(f->integer(L("Allowed missing frames"),gap,0,16))spectrumSettings_.tracking.maxGapFrames=unsigned(gap);
    if(f->integer(L("Min. track frames"),minimum,1,256))spectrumSettings_.tracking.minFrames=unsigned(minimum);
    f->number(L("Fundamental from / Hz"),harmonics.minimumHz,1,1e6,1,"%.2f");
    f->number(L("Fundamental to / Hz"),harmonics.maximumHz,1,1e6,1,"%.2f");
    f->number(L("Harmonic match / cents"),harmonics.toleranceCents,1,100,1,"%.1f");
    f->number(L("Minimum peak SNR / dB"),harmonics.minimumSnrDb,0,60,1,"%.1f");
    f->integer(L("Max. groups"),harmonics.maximumGroups,1,16);
    f->integer(L("Max. harmonic order"),harmonics.maximumPartial,2,32);
    f->integer(L("Min. harmonic matches"),harmonics.minimumMatches,2,32);
    f->pushDisabled(spectrumPath_.empty());
    if(f->button(L("Apply harmonic settings and analyze")))try{startSpectrumAnalysis();}catch(const std::exception &e){spectrumError_=e.what();}
    f->popDisabled();f->popDisabled();
    f->dim(L("Settings apply on Analyze. Isolated peaks have no harmonic confirmation; inferred fundamentals are not quantized."));
    if(!document_.spectralMasks.empty()){
        f->separator();f->heading(L("Saved spectral masks"));f->pushDisabled(busy);
        for(std::size_t i=0;i<document_.spectralMasks.size();++i){const auto &mask=document_.spectralMasks[i];gui::Gui::Scope scope(g(),mask.id);const auto name=pathToUtf8(pathFromUtf8(mask.asset).filename())+" / "+std::to_string(mask.startSeconds)+" s / "+std::to_string(mask.grid.minimumHz)+"-"+std::to_string(mask.grid.maximumHz)+" Hz";
            if(f->button(name))try{loadSpectralMask(i);}catch(const std::exception &e){spectrumError_=e.what();}
        }f->popDisabled();
    }
    endDialog("spectrum",f,720);
}
}
