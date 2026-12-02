// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2RestoreTransaction.h"
namespace cw {
bool restoreSf2Transaction(std::span<const Sf2RestoreTarget> targets) noexcept {
    if(targets.size()>32)return false;
    for(std::size_t i=0;i<targets.size();++i){
        const auto &target=targets[i];
        if(!target.receiver || target.receiver->restoreNotesStaged() ||
           target.receiver->sampleRate()!=targets[0].receiver->sampleRate())return false;
        for(std::size_t j=0;j<i;++j)if(targets[j].receiver==target.receiver)return false;
        for(const auto &request:target.notes){
            if(!request.source)return false;
            for(const auto &other:targets)if(request.source==other.receiver)return false;
        }
    }
    std::size_t staged=0;
    for(const auto &target:targets){
        if(!target.receiver->stageRestoreNotesAtBoundary(target.notes,target.controls,target.gates,target.tails)){
            while(staged)targets[--staged].receiver->rollbackRestoreNotesAtBoundary();
            return false;
        }
        ++staged;
    }
    // The same owner has made no intervening mutations. Every fallible native
    // operation has completed; these registry commits cannot fail.
    for(const auto &target:targets)target.receiver->commitRestoreNotesAtBoundary();
    return true;
}
}
