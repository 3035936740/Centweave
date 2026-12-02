// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <optional>
#include <type_traits>
#include <utility>
namespace cw {
struct MixEditResult {
    bool applied=false,needsStop=false;
    std::array<char,256> reason{}; // Error capture must not allocate after OOM.
};
// GUI only. A failed gesture has no history commit; restore the owned snapshot
// by move/swap rather than allocating another document while memory is scarce.
// The caller stops/releases the graph if it cannot restore all mixer settings.
template<class Apply> MixEditResult tryApplyMixEdit(Document &document,std::optional<Document> &before,Apply &&apply){
    static_assert(std::is_nothrow_swappable_v<Document>);
    auto rollback=[&](const char *reason) noexcept {
        MixEditResult result;
        std::copy_n(reason,std::min(std::strlen(reason),result.reason.size()-1),result.reason.begin());
        if(!before){result.needsStop=true;return result;}
        std::swap(document,*before);before.reset();
        try{apply(document);}catch(...){result.needsStop=true;}
        return result;
    };
    try{apply(document);return {true,false,{}};}
    catch(const std::exception &error){return rollback(error.what());}
    catch(...){return rollback("Mixer update failed");}
}
} // namespace cw
