// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace cw {
class IInstrument;
struct PlaybackEvent;
void dispatchExpression(IInstrument &,const PlaybackEvent &);
void restoreExpressions(IInstrument &,const PlaybackEvent &);
bool restorePlaybackNote(IInstrument &,const PlaybackEvent &,std::uint64_t,double,std::uint64_t);
}
