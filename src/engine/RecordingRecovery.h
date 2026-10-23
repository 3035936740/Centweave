// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <sndfile.h>
namespace cw {
struct RecordingOrigin {double beat=0;std::string snapshot;double sourceOffsetSeconds=0;std::int64_t compensationFrames=0;bool placementSpecified=false;}; // Snapshot filename in the recording folder.
struct RecordingTake {
    std::filesystem::path journal,wav,snapshot;
    unsigned rate=0,channels=0;
    std::uint64_t confirmed=0,captured=0,dropped=0,dataOffset=0;
    double beat=0,sourceOffsetSeconds=0;
    std::int64_t compensationFrames=0;
    bool placementSpecified=false;
    bool closed=false,acknowledged=false,active=false;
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
    void checkpoint(std::uint64_t confirmed,std::uint64_t captured,std::uint64_t dropped,bool closed);
    void releaseLock();
};
struct RecordingScan {std::vector<RecordingTake> takes;bool truncated=false;};
RecordingTake readRecordingTake(const std::filesystem::path &journal);
RecordingScan scanRecordings(const std::filesystem::path &folder,const std::atomic<bool> *cancel=nullptr);
struct RecoveredRecording {std::filesystem::path path;std::uint64_t frames=0,missingFrames=0;double beat=0,sourceOffsetSeconds=0;};
RecoveredRecording recoverRecording(const std::filesystem::path &journal,const std::filesystem::path &destination,const std::atomic<bool> *cancel=nullptr);
void acknowledgeRecording(const std::filesystem::path &journal);
}
