// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "instruments/rastertone/RasterInstrument.h"
#include "core/Paths.h"
#include "instruments/additive/AdditiveInstrument.h"
#include "instruments/drumpads/DrumPadInstrument.h"
#include <algorithm>
namespace cw {
namespace {class SilentInstrument final:public IInstrument {
public:
    bool noteOn(std::uint64_t,double,double) override{return false;}
    void noteOff(std::uint64_t) override{}
    void releaseAllNotes(std::uint64_t=UINT64_MAX) override{}
    void silence() override{}
    void render(float *out,int frames) override{std::fill_n(out,frames*2,0.f);}
    std::size_t logicalVoices() const override{return 0;}
};}
bool isBuiltinInstrument(const Channel &c) noexcept{return c.kind=="sampler" || c.kind=="sf2" || c.kind=="raster" || c.kind=="additive" || c.kind=="drumpad";}
bool sameInstrumentSource(const Channel &a,const Channel &b) noexcept{return a.kind==b.kind && a.asset==b.asset && a.bank==b.bank && a.preset==b.preset && a.sampler==b.sampler && a.pluginState==b.pluginState && a.sf2Tone==b.sf2Tone;}
std::unique_ptr<IInstrument> makeBuiltinInstrument(const Channel &c,const std::filesystem::path &root,double rate,bool offline,const std::filesystem::path &overrideFile,const Document *timeline){
    if(!isBuiltinInstrument(c))throw std::invalid_argument("Source requires a native plugin owner");
    if(c.kind=="additive")return std::make_unique<AdditiveInstrument>(rate,readAdditiveSettings(c.pluginState));
    if(c.kind=="drumpad")return makeDrumPadInstrument(readDrumKit(c.pluginState),root,rate,offline);
    if(c.kind=="raster")return std::make_unique<RasterInstrument>(rate,c.preset,c.sampler,c.pluginState);
    if(c.kind=="sampler" && c.asset.empty() && overrideFile.empty())return std::make_unique<SilentInstrument>();
    auto path=overrideFile.empty()?pathFromUtf8(c.asset):overrideFile;if(path.is_relative())path=root/path;
    if(c.kind=="sf2")return std::make_unique<Sf2Instrument>(path,rate,c.bank,c.preset,c.sf2Tone);
    return std::make_unique<SamplerInstrument>(path,rate,c.sampler,offline,SampleLoadMode::Automatic,timeline);
}
}
