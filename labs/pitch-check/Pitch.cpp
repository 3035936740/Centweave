// SPDX-License-Identifier: MIT
#include "Pitch.h"
#include <miniaudio.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>

namespace pitch {
namespace {
// First credible YIN minimum, independent of the requested pitch. Skip samples
// in the sum at high rates, but retain the original clock for lag refinement.
std::optional<double> estimate(std::span<const double> x,unsigned rate) {
    const double mean=std::accumulate(x.begin(),x.end(),0.)/x.size();
    double power=0;
    for(double v:x)power+=(v-mean)*(v-mean);
    if(!(power>x.size()*1e-10))return {};
    const int stride=std::max(1u,rate/24000);
    const int limit=int(std::ceil(rate/29.5));
    const int overlap=int(x.size())/2;
    auto difference=[&](int lag) {
        double sum=0;
        for(int i=0;i<overlap;i+=stride) {
            const double delta=x[i]-x[i+lag];
            sum+=delta*delta;
        }
        return sum;
    };
    double cumulative=0,previous=1;
    for(int t=stride;t<=limit+stride;t+=stride) {
        const double d=difference(t);
        cumulative+=d;
        const double score=cumulative>0?d*(t/stride)/cumulative:1;
        if(previous<.12 && score>=previous && t>2*stride) {
            const int guess=t-stride;
            if(guess<rate/2200.)return {};
            // Interpolate at a longer integer multiple to reduce sub-sample bias.
            const auto refine=[&](int center,int radius) {
                int best=center;
                double cost=difference(center);
                for(int k=center-radius;k<=center+radius;++k) {
                    double error=difference(k);
                    if(error<cost){cost=error;best=k;}
                }
                const double a=difference(best-1),b=difference(best+1);
                const double curve=a+b-2*cost;
                return best+(curve>0?std::clamp((a-b)/(2*curve),-.5,.5):0.);
            };
            const double period=refine(guess,stride);
            const int cycles=std::clamp(int(.06*rate/period),1,64);
            const double lag=refine(int(std::round(period*cycles)),stride+1);
            const double hz=rate*cycles/lag;
            if(hz<29.9 || hz>2001 || difference(int(std::round(lag)))>.6*power/(2*stride))return {};
            return hz;
        }
        previous=score;
    }
    return {};
}
}

double Report::cents(double hz) const {return 1200*std::log2(hz/target);}

Report analyze(const Request &r,std::stop_token cancel) {
    Report report;
    report.target=r.hz*std::exp2(r.offset/1200.);
    if(!(report.target>=30 && report.target<=2000 && r.hz>0 && std::isfinite(r.offset)))
        throw std::runtime_error("叠加偏移后的目标频率须在 30–2000 Hz 之间。");
    if(!(r.start>=0 && std::isfinite(r.start) && r.duration>=.16 && r.duration<=30))
        throw std::runtime_error("起点须为非负数，时长须为 0.16–30 秒。");
    ma_decoder decoder{};
    auto config=ma_decoder_config_init(ma_format_f32,0,0);
#ifdef _WIN32
    const auto status=ma_decoder_init_file_w(r.file.c_str(),&config,&decoder);
#else
    const auto status=ma_decoder_init_file(r.file.c_str(),&config,&decoder);
#endif
    if(status!=MA_SUCCESS)throw std::runtime_error("无法打开音频文件，请检查路径和文件格式。");
    std::unique_ptr<ma_decoder,decltype(&ma_decoder_uninit)> guard(&decoder,ma_decoder_uninit);
    report.rate=decoder.outputSampleRate;
    const auto rate=report.rate,channels=decoder.outputChannels;
    if(rate<8000 || rate>384000 || !channels || channels>2)
        throw std::runtime_error("仅支持 8–384 kHz 的单声道或立体声音频。");
    if(channels==1 && r.channel==Channel::Right)throw std::runtime_error("单声道文件没有右声道。");
    ma_uint64 length=0;
    if(ma_decoder_get_length_in_pcm_frames(&decoder,&length)!=MA_SUCCESS ||
       r.start>=double(length)/rate || r.start*rate>=9e18)
        throw std::runtime_error("起点超出音频长度，或无法确定文件长度。");
    const auto first=ma_uint64(std::llround(r.start*rate));
    const auto available=std::min(length-first,ma_uint64(std::llround(r.duration*rate)));
    const auto window=ma_uint64(std::llround(.16*rate));
    if(available<window)throw std::runtime_error("可用选段不足 0.16 秒。");
    const auto count=std::min<ma_uint64>(100,1+(available-window)/(rate/20));
    std::vector<float> buffer(window*channels);
    std::vector<double> mono(window);
    std::vector<double> errors;
    for(ma_uint64 i=0;i<count;++i) {
        if(cancel.stop_requested())throw std::runtime_error("已取消检测。");
        const auto pos=first+(available-window)*i/std::max<ma_uint64>(1,count-1);
        ma_uint64 read=0;
        if(ma_decoder_seek_to_pcm_frame(&decoder,pos)!=MA_SUCCESS ||
           ma_decoder_read_pcm_frames(&decoder,buffer.data(),window,&read)!=MA_SUCCESS || read!=window)
            throw std::runtime_error("读取选段失败，文件可能已损坏。");
        for(std::size_t j=0;j<window;++j) {
            const double l=buffer[j*channels],right=buffer[j*channels+channels-1];
            mono[j]=r.channel==Channel::Mix?(l+right)*.5:r.channel==Channel::Left?l:right;
            if(!std::isfinite(mono[j]))throw std::runtime_error("音频含有非有限采样值。");
        }
        auto hz=estimate(mono,rate);
        report.frames.push_back({(pos+window*.5)/rate,hz});
        if(hz)errors.push_back(report.cents(*hz));
    }
    if(errors.empty())throw std::runtime_error("没有检测到稳定基频，请选择持续单音并检查声道。");
    std::ranges::sort(errors);
    report.valid=errors.size();
    report.low=errors.front();
    report.high=errors.back();
    report.median=.5*(errors[(errors.size()-1)/2]+errors[errors.size()/2]);
    report.rms=std::sqrt(std::inner_product(errors.begin(),errors.end(),errors.begin(),0.)/errors.size());
    return report;
}
}
