// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/HostPitchDsp.h"
#include "engine/StretchBackend.h"
#include <algorithm>
#include <cstring>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace cw {
namespace {
constexpr int radius=16, taps=radius*2, phases=256, bands=16;
using Kernel=std::array<float,taps>;
using Filters=std::array<std::array<Kernel,phases+1>,bands+1>;

// One immutable table for every channel and instance. Select the next narrower
// band when reading faster than unity, then interpolate the fractional delay.
const Filters &filters() {
    static const auto table=[] {
        auto result=std::make_unique<Filters>();
        constexpr double pi=std::numbers::pi;
        for(int b=0;b<=bands;++b){
            const double cutoff=std::exp2(-2.*b/bands);
            for(int p=0;p<=phases;++p){
                auto &row=(*result)[b][p];
                double sum=0;
                for(int k=0;k<taps;++k){
                    const double x=k+1-radius-double(p)/phases;
                    const double w=.42+.5*std::cos(pi*x/radius)+.08*std::cos(2*pi*x/radius);
                    const double h=x==0 ? cutoff : std::sin(pi*cutoff*x)/(pi*x);
                    row[k]=float(w*h);
                    sum+=row[k];
                }
                for(float &v:row)v=float(v/sum);
            }
        }
        return result;
    }();
    return *table;
}

struct Position {
    std::int64_t index=-1;
    double fraction=0;
    unsigned band=0;
};
using Stereo=std::array<float,2>;
using Planar=std::array<std::array<float,HostPitchDsp::block>,2>;
struct Bus {
    std::vector<Stereo> ring;
    Planar in{},out{};
};
} // namespace

struct HostPitchDsp::Impl {
    HostPitchMode mode;
    unsigned pluginLatency,delay=0,frames=0;
    std::vector<Bus> buses;
    std::unique_ptr<signalsmith::stretch::SignalsmithStretch<float>> stretch;
    bool sharedInput=false,processed=false;
    std::uint32_t monoPorts=0,silentPorts=0;
    const Filters *kernel=nullptr;
    std::vector<Position> clock;
    std::array<Position,block> reads{};
    std::vector<double> ratios;
    std::array<double,block> changes{};
    std::uint64_t rendered=0,base=0,whole=0,elapsed=0;
    double fraction=0;

    Impl(double rate,HostPitchMode m,unsigned count,unsigned latency)
        :mode(m),pluginLatency(latency) {
        if(!(rate>=8000 && rate<=384000) || !count || count>32 || latency>65536)
            throw std::runtime_error("Unsupported host pitch rate, bus count or latency");
        buses.resize(count);
        if(mode==HostPitchMode::Resample){
            kernel=&filters();
            // A delayed *project* clock, not a fixed source delay. Even at
            // the slowest rate all future FIR taps and the plugin's own PDC
            // are available. No speculative render across the next event.
            delay=unsigned((latency+radius)/minRatio);
            clock.resize(delay);
            const auto size=std::size_t((delay+block+2)*maxRatio)+taps;
            if(size*count>8*1024*1024)throw std::runtime_error("Host pitch delay memory limit");
            for(auto &bus:buses)bus.ring.resize(size);
        }else{
            // One analysis clock and phase reference per voice across all its
            // ports. Separate pitch shifters can disagree on the phase of a
            // correlated main/send pair and change the sound when summed.
            stretch=std::make_unique<signalsmith::stretch::SignalsmithStretch<float>>(42);
            const int hop=1<<std::clamp(int(std::lround(std::log2(rate*512./48000.))),7,12);
            stretch->configure(int(count*2),hop*4,hop,true);
            stretch->setLinkedOutputPorts(count>1);
            stretch->setPrimingVerticalReuse(true);
            delay=latency+unsigned(stretch->inputLatency()+stretch->outputLatency());
            ratios.resize(latency+unsigned(stretch->inputLatency()),1.);
            // Prime the non-silent path on the stopped control owner.
            for(auto &bus:buses)bus.in[0][0]=bus.in[1][0]=.1f;
            stretch->setTransposeFactor(1.01f);
            for(unsigned i=0;i<delay-latency+block;i+=block)processPorts(0,block);
            for(auto &bus:buses)bus.in[0][0]=bus.in[1][0]=0;
            reset();
        }
    }

    void processPorts(unsigned offset,unsigned n) noexcept {
        const float *in[64];
        float *out[64];
        for(unsigned b=0;b<buses.size();++b)for(unsigned c=0;c<2;++c){
            in[2*b+c]=buses[b].in[c].data()+offset;
            out[2*b+c]=buses[b].out[c].data()+offset;
        }
        stretch->process(in,int(n),out,int(n));
    }

    void reset() noexcept {
        whole=rendered=base=elapsed=frames=0;
        fraction=0;
        // The elapsed counter invalidates the old history, including both
        // sides of the sinc kernel. No clearing of a large delay ring here.
        if(stretch){
            stretch->reset();
            stretch->resetRandomSeed(42);
            sharedInput=buses.size()==1;
            stretch->setIdenticalInputChannels(sharedInput);
            monoPorts=silentPorts=sharedInput?0:~std::uint32_t(0)>>(32-buses.size());
        }
    }

    int begin(unsigned n,double ratio) noexcept {
        if(!n || n>block || !(ratio>=minRatio && ratio<=maxRatio))return -1;
        frames=n;
        base=rendered;
        if(mode==HostPitchMode::KeepTime){
            processed=false;
            for(unsigned i=0;i<n;++i,++elapsed){
                auto &value=ratios[elapsed%ratios.size()];
                changes[i]=elapsed<ratios.size()?ratio:value;
                value=ratio;
            }
            rendered+=n;
            return int(n);
        }
        const unsigned band=ratio<=1 ? 0 : unsigned(std::min(double(bands),std::ceil(std::log2(ratio)*(bands/2))));
        for(unsigned i=0;i<n;++i,++elapsed){
            auto &position=clock[elapsed%delay];
            reads[i]=elapsed<delay?Position{}:position;
            position={std::int64_t(whole)+pluginLatency,fraction,band};
            fraction+=ratio;
            const unsigned advance=unsigned(fraction);
            fraction-=advance;
            whole+=advance;
        }
        // Carry both the fractional clock and the previously produced sample.
        rendered=whole+(fraction>0);
        return int(rendered-base);
    }

    void input(unsigned b,unsigned offset,const float *samples,unsigned count) noexcept {
        auto &bus=buses[b];
        if(stretch){
            for(unsigned i=0;i<count;++i)for(unsigned c=0;c<2;++c)bus.in[c][offset+i]=samples[2*i+c];
        }else{
            auto at=(base+offset)%bus.ring.size();
            for(unsigned i=0;i<count;++i){
                bus.ring[at]={samples[2*i],samples[2*i+1]};
                if(++at==bus.ring.size())at=0;
            }
        }
    }

    void processTimeBlock() noexcept {
        // Both histories stay live, including for the first stereo sample.
        const auto &input=buses.front().in;
        if(sharedInput && std::memcmp(input[0].data(),input[1].data(),frames*sizeof(float))){
            sharedInput=false;
            stretch->separateInputChannelsNextBlock();
        }
        // Some multi-out patches duplicate L/R independently on each port
        // and start with unused sends. Only share work for exact matches
        // since reset, never based on peak, tolerance or a single quiet block.
        if(monoPorts || silentPorts){
            for(unsigned b=0;b<buses.size();++b){
                const auto bit=std::uint32_t(1)<<b;
                if(!(monoPorts&bit))continue;
                const auto &pair=buses[b].in;
                if(std::memcmp(pair[0].data(),pair[1].data(),frames*sizeof(float))){
                    monoPorts&=~bit;
                    silentPorts&=~bit;
                }else if((silentPorts&bit) && std::any_of(pair[0].begin(),pair[0].begin()+frames,
                                                         [](float v){return v!=0.f;})){
                    silentPorts&=~bit;
                }
            }
            stretch->setLinkedPortHistory(monoPorts,silentPorts);
        }
        for(unsigned i=0;i<frames;){
            unsigned end=i+1;
            while(end<frames && changes[end]==changes[i])++end;
            stretch->setTransposeFactor(float(changes[i]));
            processPorts(i,end-i);
            i=end;
        }
        processed=true;
    }

    void output(unsigned b,float *out) noexcept {
        auto &bus=buses[b];
        if(stretch){
            if(!processed)processTimeBlock();
            for(unsigned i=0;i<frames;++i)for(unsigned c=0;c<2;++c)out[i*2+c]=bus.out[c][i];
            return;
        }
        const auto size=bus.ring.size();
        for(unsigned i=0;i<frames;++i){
            const auto &p=reads[i];
            if(p.index<0){out[2*i]=out[2*i+1]=0;continue;}
            if(!p.band && !p.fraction){
                const auto &s=bus.ring[std::uint64_t(p.index)%size];
                out[2*i]=s[0];out[2*i+1]=s[1];continue;
            }
            const double scaled=p.fraction*phases;
            const int phase=int(scaled);
            const float f=float(scaled-phase);
            const auto &a=(*kernel)[p.band][phase],&z=(*kernel)[p.band][phase+1];
            const auto first=p.index+1-radius;
            unsigned k=first<0?unsigned(-first):0u;
            auto at=std::uint64_t(first+k)%size;
            float l=0,r=0;
            for(;k<taps;++k){
                const float h=a[k]+(z[k]-a[k])*f;
                l+=h*bus.ring[at][0];r+=h*bus.ring[at][1];
                if(++at==size)at=0;
            }
            out[2*i]=l;out[2*i+1]=r;
        }
    }
};

HostPitchDsp::HostPitchDsp(double rate,HostPitchMode mode,unsigned buses,unsigned latency)
    :impl_(std::make_unique<Impl>(rate,mode,buses,latency)){}
HostPitchDsp::~HostPitchDsp()=default;
void HostPitchDsp::setVoiceLane(std::uint64_t ordinal) noexcept {
    if(impl_->mode!=HostPitchMode::KeepTime)return;
    // Spread synthesis deadlines across voices while keeping all ports aligned.
    static constexpr unsigned lanes[]{0,7,4,3,6,1,2,5};
    impl_->stretch->setSynthesisLane(lanes[ordinal%8]);
}
unsigned HostPitchDsp::latency() const noexcept {return impl_->delay;}
void HostPitchDsp::reset() noexcept {impl_->reset();}
int HostPitchDsp::begin(unsigned n,double r) noexcept {return impl_->begin(n,r);}
void HostPitchDsp::input(unsigned b,unsigned offset,const float *s,unsigned n) noexcept {impl_->input(b,offset,s,n);}
void HostPitchDsp::output(unsigned b,float *s) noexcept {impl_->output(b,s);}
std::uint64_t HostPitchDsp::sourceFrames() const noexcept {return impl_->rendered;}
} // namespace cw
