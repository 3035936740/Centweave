// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Opt-in live endpoint test. Use a disposable document and capture before muting.
using Clock=std::chrono::steady_clock;
struct Probe final: AudioCallbackObserver {
    struct Block {
        double energy=0.,peak=0.;
        std::uint64_t frames=0,quiet=0,gap=0,gapEnd=0;
        double db() const {return 10.*std::log10(std::max(1.e-16,energy/(2.*std::max(1.,double(frames)))));}
    };
    std::array<Block,24> blocks{};
    std::atomic<unsigned> phase{0};
    void enter() noexcept override {}
    void leave(float *pcm,std::uint32_t frames) noexcept override {
        auto &b=blocks[phase.load(std::memory_order_relaxed)];
        for(unsigned i=0;i<frames;++i) {
            const double l=pcm[2*i],r=pcm[2*i+1],v=std::max(std::abs(l),std::abs(r));
            b.peak=std::max(b.peak,v);
            b.energy+=l*l+r*r;
            if(v>1.e-5)b.quiet=0;
            else if(++b.quiet>b.gap){b.gap=b.quiet;b.gapEnd=b.frames+i+1;}
        }
        b.frames+=frames;
        std::fill_n(pcm,2*frames,0.f);
    }
} probe;
// Destroy both devices before their observer even if the plugin fails to open.
struct Cleanup {
    std::unique_ptr<AppShell> &shell;
    ~Cleanup(){shell.reset();}
} cleanup{owner};
require(std::filesystem::exists(fixture),"Provide --fixture with a local instrument");
app.isolatePlugins_=app.isolatePluginsDraft_=!deviceCase.ends_with("-direct");
auto &instrument=app.document_.channels.front();
instrument.kind=pluginFileKind(fixture);
instrument.asset=pathToUtf8(std::filesystem::absolute(fixture));
instrument.name=pathToUtf8(fixture.stem());
app.headlessAudio_=false;
app.device_=std::make_unique<MiniaudioBackend>(app.engine_,app.audioSettings_);
app.device_->attachObserver(&probe);
app.auditionDevice_=std::make_unique<MiniaudioBackend>(app.auditionEngine_,app.audioSettings_);
auto &device=*app.auditionDevice_;
device.attachObserver(&probe);
device.enableTiming(true);
const double rate=device.sampleRate();
std::cout<<"device="<<device.name()<<" rate="<<rate<<" period="<<device.period()
         <<" instrument="<<instrument.asset<<" isolated="<<app.isolatePlugins_<<std::endl;
auto &part=app.document_.patterns.front();
notes.resize(1);
notes[0].pitch.value=256.;
if(deviceCase.ends_with("-soft"))notes[0].velocity=.25;
std::cout<<"velocity="<<notes[0].velocity<<std::endl;
app.refreshSaveState();
gui::Surface display;
display.resize(1440,900);
gui::ParallelRenderer painter;
const auto epoch=Clock::now();
const auto now=[&]{return std::chrono::duration<double>(Clock::now()-epoch).count();};
const auto draw=[&](gui::Input in) {
    const double begin=now();
    gui.beginFrame(in,1440,900,time+begin);
    app.draw(gui);
    gui.endFrame();
    const auto drawMs=1000.*(now()-begin);
    painter.render(display,gui.drawOrder(),1,gui.theme().desktop);
    return drawMs;
};
const auto grip=[&]{return position(notes.front(),9);};
const auto point=[&](double hz){return position(Note{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,hz,{}}},2);};
const auto startLink=[&]{
    draw({});draw({});
    gui::Input in;in.mouse=grip();draw(in);
    in.buttons[0]=true;in.presses[0]=1;draw(in);
    in.buttons[0]=false;in.presses[0]=0;in.releases[0]=1;draw(in);
    require(!app.rollPitchLinkGesture_.source.empty(),"Link grip not captured");
};
const auto cancel=[&](gui::Vec2 at){
    gui::Input esc;esc.mouse=at;esc.keys.push_back({gui::Key::Escape,0,false});draw(esc);
    require(!app.keyboardId_ && !app.linkPreviewId_ && app.rollPitchLinkGesture_.source.empty(),
            "Escape left a held preview");
};
app.linkSnap_=buildLinkSnap({});
startLink();
gui::Input warm;warm.mouse=point(320.);
const auto cold=draw(warm);
std::cout<<"first_event_ms="<<cold<<" status="<<app.status_<<std::endl;
const double waiting=now();
double worstPending=0.;
while(!app.auditioning_ && app.linkPreviewId_ && now()-waiting<20.) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    worstPending=std::max(worstPending,draw(warm));
}
std::cout<<"cold_wait_ms="<<1000.*(now()-waiting)<<" pending_draw_max_ms="<<worstPending<<std::endl;
require(app.linkPreviewId_ && app.auditioning_ && device.running(),app.status_.c_str());
std::this_thread::sleep_for(std::chrono::milliseconds(420));
cancel(warm.mouse);
bool ok=cold<100. && worstPending<100.;
for(unsigned run=0;run<4;++run) {
    const bool fjs=run>=2,tab=run%2;
    auto &settings=part.fjs;
    settings.enabled=fjs;
    if(run==2)setFjsOrigin(part,"a",{0,0,4});
    LinkSnapSettings snap;
    snap.subgroup="2.3.5.7.11";
    if(tab && !fjs){snap.only=true;snap.custom="5/4,81/64,11/9";}
    app.linkSnap_=buildLinkSnap(snap);
    app.refreshSaveState();
    const auto original=app.document_;
    startLink();
    const auto before=device.callbackTiming();
    const auto phase=1+run*5;
    probe.phase=phase;
    const double start=now();
    double last=start;
    std::vector<double> costs,intervals;
    unsigned triggers=0;
    std::uint64_t id=0;
    gui::Input in;
    if(tab){in.heldKeys[std::size_t(gui::Key::Tab)]=true;in.keys.push_back({gui::Key::Tab,0,false});}
    while(now()-start<(tab?6.:4.)) {
        const auto t=now();
        if(!costs.empty())intervals.push_back((t-last)*1000.);
        last=t;
        const double sweep=std::abs(std::fmod((t-start)*4.,2.)-1.);
        in.mouse=point(tab?320.:440.*std::exp2((49.+34.*sweep-69.)/12.));
        costs.push_back(draw(in));in.keys.clear();
        if(app.linkPreviewId_ && app.linkPreviewId_!=id){
            id=app.linkPreviewId_;++triggers;
            require(std::abs(app.keyboardHz_-app.rollPitchLinkGesture_.previewHz)<1.e-8 &&
                    app.keyboardVelocity_==notes.front().velocity,"Preview changed pitch or velocity");
        }
        require(!app.pluginFailure_ && app.auditioning_ && device.running(),app.status_.c_str());
        std::this_thread::sleep_until(epoch+std::chrono::duration<double>(t+.008));
    }
    const auto after=device.callbackTiming();
    if(tab) {
        // Stop repeating without dismissing the gesture. The same stationary
        // pointer must not sustain the voice or trigger another note.
        in.heldKeys={};
        const auto end=now()+.45;
        do{draw(in);std::this_thread::sleep_for(std::chrono::milliseconds(10));}while(now()<end);
        require(!app.keyboardId_ && !app.linkPreviewId_,"Tab release kept the preview active");
    }
    cancel(in.mouse);
    require(original==app.document_,"Preview edited the project");
    for(unsigned s=1;s<=4;++s) {
        probe.phase=phase+s;
        const auto until=now()+1.;
        while(now()<until){draw({});std::this_thread::sleep_for(std::chrono::milliseconds(30));}
    }
    const auto p99=[](std::vector<double> &v){std::sort(v.begin(),v.end());return v.empty()?0.:v[(v.size()-1)*99/100];};
    std::cout<<"run="<<run<<" mode="<<(fjs?"FJS":"regular")<<" input="<<(tab?"tab":"mouse")
             <<" triggers="<<triggers<<" frames="<<costs.size()<<" ui_p99_ms="<<p99(costs)<<" ui_max_ms="<<costs.back()
             <<" frame_p99_ms="<<p99(intervals)<<" frame_max_ms="<<(intervals.empty()?0.:intervals.back())
             <<" callbacks="<<after.callbacks-before.callbacks<<" over="<<after.overBudget-before.overBudget
             <<" dropped="<<app.auditionEngine_.droppedPreviewEvents()<<" late="<<app.auditionEngine_.latePreviewEvents()<<std::endl;
    ok &= triggers>(tab?20u:40u) && before.coherent && after.coherent && after.callbacks>before.callbacks &&
          after.overBudget==before.overBudget && !app.auditionEngine_.droppedPreviewEvents();
}
const auto timing=device.callbackTiming();
const auto mix=device.mixTiming();
require(device.stop(),"Device failed to stop");
std::cout<<"callbacks="<<timing.callbacks<<" max_ms="<<timing.maxNs/1.e6<<" p99_load="<<timing.percentile(.99)
         <<" over="<<timing.overBudget<<" max_interval_ms="<<timing.maxIntervalNs/1.e6
         <<" dsp_over="<<mix.fullWorkOverBudget<<" dsp_max_ms="<<mix.maxFullWorkNs/1.e6<<std::endl;
for(unsigned run=0;run<4;++run) {
    const unsigned n=1+run*5;
    const auto &active=probe.blocks[n];
    std::cout<<"run="<<run<<" rms_db="<<active.db()<<" peak="<<active.peak<<" longest_quiet_ms="<<1000.*active.gap/rate
             <<" quiet_start_ms="<<1000.*(active.gapEnd-active.gap)/rate<<" tail_db=";
    for(unsigned s=1;s<=4;++s)std::cout<<" "<<probe.blocks[n+s].db();
    std::cout<<std::endl;
    ok &= active.peak>1.e-5 && active.peak<=.951 && active.gap<rate*.5 &&
          probe.blocks[n+4].frames>rate*.8 && probe.blocks[n+4].db()<-75.;
}
require(ok,"Inspect preview activity, callback deadlines, gaps and post-release audio");
return 0;
