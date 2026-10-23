// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioInputBridge.h"
#include "engine/LatencyCalibration.h"
#include <algorithm>
#include <cmath>
#include <vector>
#include <stdexcept>
inline void driveSyntheticLoopback(cw::AudioInputBridge &bridge,unsigned rate,unsigned delay,bool inverted=false,int driftPerSecond=0,unsigned channels=1,unsigned inputChannel=0){
    const auto total=rate*13/4;std::vector<float> reference(std::size_t(total)*2),zeros(total);
    cw::LatencyCalibration emitter(rate);emitter.process(zeros.data(),1,reference.data(),total);
    constexpr unsigned blocks[]{17,256,111,64,193};unsigned frame=0,block=0;
    while(frame<total){const auto count=std::min(blocks[block++%5],total-frame);std::vector<float> input(std::size_t(count)*channels),output(std::size_t(count)*2);
        for(unsigned i=0;i<count;++i){const auto absolute=frame+i;const auto source=std::int64_t(absolute)-delay-std::int64_t(absolute/rate)*driftPerSecond;
            const auto value=source>=0 && source<total?reference[std::size_t(source)*2]:0.f;
            input[std::size_t(i)*channels+inputChannel]=float((inverted?-.4:.4)*value+.001*std::sin(absolute*.031)+.03);
        }
        bridge.process(input.data(),output.data(),count);
        for(unsigned i=0;i<count*2;++i)if(output[i]!=reference[std::size_t(frame)*2+i])throw std::runtime_error("Calibration did not bypass Mixer or split its output correctly");
        frame+=count;
    }
}
