// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PlaybackCursor.h"

namespace cw {
// Device timestamps use an unfolded frame count, even when the playhead
// crosses a loop inside a callback. Never run past completed audio or
// extrapolate through a gap, count-in, seek or stopped transport.
inline std::uint64_t playheadFrame(const PlaybackCursorSnapshot &cursor, std::int64_t atTime) {
    if(atTime<0 || (cursor.mode!=PlaybackCursorMode::Playing && cursor.mode!=PlaybackCursorMode::SourceTransition))
        return cursor.frame;
    const auto end=cursor.frame+cursor.transportIteration;
    const auto frame=std::uint64_t(atTime);
    if(frame>=end)return cursor.frame;
    const auto lag=end-frame;
    if(lag>cursor.callbackFrames && lag>cursor.sampleRate*.1)return cursor.frame;
    if(cursor.loop && cursor.transportIteration && cursor.loopEnd>cursor.loopStart &&
       cursor.frame>=cursor.loopStart && lag>cursor.frame-cursor.loopStart) {
        const auto beforeWrap=lag-(cursor.frame-cursor.loopStart);
        return cursor.loopEnd-1-(beforeWrap-1)%(cursor.loopEnd-cursor.loopStart);
    }
    return lag<=cursor.frame?cursor.frame-lag:cursor.frame;
}
} // namespace cw
