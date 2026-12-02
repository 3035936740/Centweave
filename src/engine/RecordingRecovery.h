// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <sndfile.h>
namespace cw {
struct RecordingLoopOrigin {
    double startBeat=0,endBeat=0;
    std::uint64_t firstFrame=0,frames=0;
    bool operator==(const RecordingLoopOrigin &) const=default;
};
void validateRecordingLoop(const RecordingLoopOrigin &,unsigned rate);
struct RecordingPunchOrigin {std::uint64_t playbackStartFrame=0;bool operator==(const RecordingPunchOrigin &) const=default;};
void validateRecordingPunch(const RecordingPunchOrigin &,unsigned rate);
struct RecordingOrigin {double beat=0;std::string snapshot;double sourceOffsetSeconds=0;std::int64_t compensationFrames=0;bool placementSpecified=false;std::optional<RecordingLoopOrigin> loop;std::optional<RecordingPunchOrigin> punch;}; // Snapshot filename in the recording folder.
struct RecordingCaptureGap {
    unsigned nativeRate=0;
    std::optional<std::uint64_t> frames;
    bool operator==(const RecordingCaptureGap &) const=default;
};
struct RecordingDeviceInterruption {
    std::optional<RecordingCaptureGap> captureGap;
};
struct RecordingTake {
    std::filesystem::path journal,wav,snapshot;
    unsigned rate=0,channels=0;
    std::uint64_t confirmed=0,captured=0,dropped=0,paddedInput=0,dataOffset=0;
    double beat=0,sourceOffsetSeconds=0;
    std::int64_t compensationFrames=0;
    bool placementSpecified=false;
    std::optional<RecordingLoopOrigin> loop;
    std::optional<RecordingPunchOrigin> punch;std::vector<std::uint64_t> punchBoundaries;
    bool closed=false,acknowledged=false,active=false;
    std::optional<RecordingDeviceInterruption> deviceInterruption;
    std::string error;
};
std::filesystem::path recordingJournalPath(const std::filesystem::path &wav);
SNDFILE *createRecordingWav(const std::filesystem::path &,unsigned rate,unsigned channels);
class RecordingJournal {
    struct Impl;
    std::unique_ptr<Impl> impl_;
  public:
    RecordingJournal(const std::filesystem::path &wav,unsigned rate,unsigned channels,std::uint64_t maximum,const RecordingOrigin &);
    ~RecordingJournal();
    void initialise(); // WAV header is flushed before this call.
    void checkpoint(std::uint64_t confirmed,std::uint64_t captured,std::uint64_t dropped,bool closed,std::span<const std::uint64_t> punchBoundaries={},std::uint64_t paddedInput=0,
                    const std::optional<RecordingDeviceInterruption> &interruption={});
    void releaseLock();
};
struct RecordingScan {std::vector<RecordingTake> takes;bool truncated=false;};
RecordingTake readRecordingTake(const std::filesystem::path &journal);
RecordingScan scanRecordings(const std::filesystem::path &folder,const std::atomic<bool> *cancel=nullptr);
struct RecoveredRecording {std::filesystem::path path;std::uint64_t frames=0,missingFrames=0;double beat=0,sourceOffsetSeconds=0;unsigned rate=0;std::int64_t compensationFrames=0;std::optional<RecordingLoopOrigin> loop;std::filesystem::path snapshot;std::optional<RecordingPunchOrigin> punch;std::vector<std::uint64_t> punchBoundaries;};
RecoveredRecording recoverRecording(const std::filesystem::path &journal,const std::filesystem::path &destination,const std::atomic<bool> *cancel=nullptr);
void acknowledgeRecording(const std::filesystem::path &journal);
}
