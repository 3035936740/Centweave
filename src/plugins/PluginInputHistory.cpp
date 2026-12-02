// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginInputHistory.h"
#include <algorithm>
#include <thread>
#include <stdexcept>
namespace cw {
PluginInputHistoryRestore restorePluginInputHistory(const std::filesystem::path &path,double rate,int index,const std::string &origin,
    std::span<const PluginPresetControl> history,const std::filesystem::path &worker,std::uint32_t bridge,std::stop_token stop){
    if(history.size()>16u*65536u)throw std::runtime_error("Plugin input history exceeds expanded device history capacity");
    PluginInputHistoryRestore result;result.preset.state=origin;result.accepted.reserve(history.size());
    // A chunk checkpoint is a full native state, not a compacted CC snapshot:
    // preserve RPN ordering, incremental commands and dynamic mapping changes.
    std::size_t first=0;do{
        const auto count=std::min<std::size_t>(4096,history.size()-first);
        PluginPresetPreparationJob job(path,rate,index,result.preset.state,history.subspan(first,count),1,worker,bridge,stop,PluginPresetPreparationJob::UnavailablePolicy::Skip);
        for(;;){job.pump();const auto status=job.status();
            if(status.phase==PluginPresetPreparationJob::Phase::Cancelled)throw PluginPresetPreparationCancelled{};
            if(status.phase==PluginPresetPreparationJob::Phase::Failed)throw std::runtime_error(status.error);
            if(status.phase==PluginPresetPreparationJob::Phase::Ready)break;std::this_thread::yield();
        }
        auto accepted=job.acceptedHistory();auto state=job.take(1);if(!state)throw std::runtime_error("Plugin input history ownership transfer failed");
        for(auto value:accepted){result.accepted.push_back(value);result.skipped+=!value;}result.preset=std::move(*state);first+=count;
    }while(first<history.size());return result;
}
PluginInputContinuation appendPluginInputDeviceHistory(const PluginInputContinuation &snapshot,std::span<const PluginInputDeviceControl> history,
    const std::filesystem::path &path,double rate,int index,const std::filesystem::path &worker,std::uint32_t bridge){
    const auto merged=mergePluginInputDeviceHistory(snapshot,snapshot.deviceSession,history);
    if(merged.controls.size()==snapshot.controls.size())return snapshot;
    const auto restored=restorePluginInputHistory(path,rate,index,snapshot.origin,merged.controls,worker,bridge);
    if(restored.accepted.size()!=merged.controls.size())throw std::runtime_error("Plugin input acceptance mask does not match its original history");
    for(std::size_t i=0;i<snapshot.controls.size();++i)if(!restored.accepted[i])throw std::runtime_error("Previously accepted plugin input control became unavailable");
    auto result=snapshot;if(result.inputOrders.empty())result.inputOrders.resize(result.controls.size(),0);
    for(std::size_t i=snapshot.controls.size();i<merged.controls.size();++i){
        if(restored.accepted[i]){result.controls.push_back(merged.controls[i]);result.inputOrders.push_back(merged.inputOrders[i]);
            if(const auto *cc=std::get_if<MidiCCMessage>(&merged.controls[i])){
                if(cc->controller==121){result.masterPitch[cc->channel]=0;if(result.masterPressure[cc->channel])result.masterPressure[cc->channel]=0;if(result.masterBrightness[cc->channel])result.masterBrightness[cc->channel]=64./127;if(result.pedals){result.pedals->damper[cc->channel]=false;result.pedals->sostenuto[cc->channel]=false;}}
                if(result.pedals && cc->controller==64)result.pedals->damper[cc->channel]=cc->value>=64;
                if(result.pedals && cc->controller==66)result.pedals->sostenuto[cc->channel]=cc->value>=64;
            }
        }
        else result.rejectedDeviceControls.push_back({merged.inputOrders[i],merged.controls[i]});
    }
    (void)planPluginInputContinuation(result);return result;
}
}
