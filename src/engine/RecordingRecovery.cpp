// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000002
#endif
#endif
#include "engine/RecordingRecovery.h"
#include "core/Model.h"
#include "core/Paths.h"
#include <sndfile.h>
#include <nlohmann/json.hpp>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <cstring>
#include <cstddef>
#include <fcntl.h>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#include <sys/file.h>
#endif
namespace cw {
namespace {
using Json=nlohmann::json;
void require(bool okay,const char *message){if(!okay)throw std::runtime_error(message);}
void checkCancel(const std::atomic<bool> *cancel){if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("Recording recovery cancelled");}
std::filesystem::path lockPath(const std::filesystem::path &journal){auto p=journal;p+=".lock";return p;}
class TakeLock {
#ifdef _WIN32
    HANDLE handle_=INVALID_HANDLE_VALUE;
#else
    int handle_=-1;
#endif
  public:
    TakeLock(const std::filesystem::path &path,bool create){
#ifdef _WIN32
        handle_=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,create?OPEN_ALWAYS:OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(handle_==INVALID_HANDLE_VALUE){const auto error=GetLastError();if(!create && error==ERROR_FILE_NOT_FOUND)return;throw std::runtime_error(error==ERROR_SHARING_VIOLATION?"Recording is still active":"Cannot lock recording checkpoint");}
#else
        handle_=::open(path.c_str(),O_RDWR|(create?O_CREAT:0),0600);if(handle_<0){if(!create && errno==ENOENT)return;throw std::runtime_error("Cannot lock recording checkpoint");}
        if(flock(handle_,LOCK_EX|LOCK_NB)){::close(handle_);handle_=-1;throw std::runtime_error("Recording is still active");}
#endif
    }
    ~TakeLock(){
#ifdef _WIN32
        if(handle_!=INVALID_HANDLE_VALUE)CloseHandle(handle_);
#else
        if(handle_>=0)::close(handle_);
#endif
    }
};
Json readJson(const std::filesystem::path &path){
#ifdef _WIN32
    // Readers keep an immutable file handle while the writer atomically replaces its name.
    const auto file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    require(file!=INVALID_HANDLE_VALUE,"Cannot read recording checkpoint");
    struct Close {HANDLE file;~Close(){CloseHandle(file);}} close{file};LARGE_INTEGER bytes{};
    BY_HANDLE_FILE_INFORMATION attributes{};require(GetFileInformationByHandle(file,&attributes) && !(attributes.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT),"Checkpoint links are not supported");
    require(GetFileSizeEx(file,&bytes) && bytes.QuadPart>=0 && bytes.QuadPart<=65536,"Recording checkpoint is too large");
    std::string text(std::size_t(bytes.QuadPart),'\0');DWORD count=0;
    require(ReadFile(file,text.data(),DWORD(text.size()),&count,nullptr) && count==text.size(),"Cannot read recording checkpoint");return Json::parse(text);
#else
    require(!std::filesystem::is_symlink(std::filesystem::symlink_status(path)),"Checkpoint links are not supported");
    require(std::filesystem::file_size(path)<=65536,"Recording checkpoint is too large");
    std::ifstream file(path,std::ios::binary);require(bool(file),"Cannot read recording checkpoint");return Json::parse(file);
#endif
}
void atomicJson(const std::filesystem::path &path,const Json &value){
    auto temp=path;temp+=".pending-"+newId();const auto data=value.dump();
    struct Cleanup {std::filesystem::path path;bool owned=false;~Cleanup(){if(owned){std::error_code ec;std::filesystem::remove(path,ec);}}} cleanup{temp};
#ifdef _WIN32
    const auto file=CreateFileW(temp.c_str(),GENERIC_WRITE|DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr);require(file!=INVALID_HANDLE_VALUE,"Cannot create recording checkpoint");
    cleanup.owned=true;
    struct Close {HANDLE file;~Close(){if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}} close{file};
    DWORD written=0;require(WriteFile(file,data.data(),DWORD(data.size()),&written,nullptr) && written==data.size() && FlushFileBuffers(file),"Cannot flush recording checkpoint");
    const auto name=std::filesystem::absolute(path).wstring();std::vector<std::byte> storage(offsetof(FILE_RENAME_INFO,FileName)+(name.size()+1)*sizeof(wchar_t));
    auto *rename=reinterpret_cast<FILE_RENAME_INFO *>(storage.data());rename->Flags=FILE_RENAME_FLAG_REPLACE_IF_EXISTS|FILE_RENAME_FLAG_POSIX_SEMANTICS;rename->RootDirectory=nullptr;rename->FileNameLength=DWORD(name.size()*sizeof(wchar_t));std::memcpy(rename->FileName,name.data(),rename->FileNameLength);
    if(SetFileInformationByHandle(file,FileRenameInfoEx,rename,DWORD(storage.size()))){require(FlushFileBuffers(file)!=0,"Cannot flush recording checkpoint");}
    else {
        const auto error=GetLastError();CloseHandle(file);close.file=INVALID_HANDLE_VALUE;
        if(error!=ERROR_INVALID_PARAMETER && error!=ERROR_NOT_SUPPORTED && error!=ERROR_INVALID_FUNCTION)throw std::runtime_error("Cannot publish recording checkpoint (Windows error "+std::to_string(error)+")");
        if(!MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))throw std::runtime_error("Cannot publish recording checkpoint (Windows error "+std::to_string(GetLastError())+")");
    }
#else
    const auto file=::open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);require(file>=0,"Cannot create recording checkpoint");
    cleanup.owned=true;
    const auto written=::write(file,data.data(),data.size());const bool okay=written==ssize_t(data.size()) && fsync(file)==0;::close(file);require(okay,"Cannot flush recording checkpoint");std::filesystem::rename(temp,path);
#endif
}
bool filenameOnly(const std::string &value){const auto path=pathFromUtf8(value);return !value.empty() && value.size()<=512 && path==path.filename() && value!="." && value!=".." && !path.is_absolute() && value.find_first_of("\\:/")==std::string::npos && value.find('\0')==std::string::npos;}
std::uint32_t little(const unsigned char *p){return std::uint32_t(p[0])|(std::uint32_t(p[1])<<8)|(std::uint32_t(p[2])<<16)|(std::uint32_t(p[3])<<24);}
std::uint64_t dataOffset(const std::filesystem::path &path){
    std::ifstream input(path,std::ios::binary);std::array<unsigned char,12> header{};input.read(reinterpret_cast<char *>(header.data()),12);
    require(bool(input) && std::string(reinterpret_cast<char *>(header.data()),4)=="RIFF" && std::string(reinterpret_cast<char *>(header.data()+8),4)=="WAVE","Invalid recording WAV header");
    std::uint64_t offset=12;const auto bytes=std::filesystem::file_size(path);
    for(unsigned i=0;i<256 && offset+8<=bytes && offset<1048576;++i){std::array<unsigned char,8> chunk{};input.seekg(std::streamoff(offset));input.read(reinterpret_cast<char *>(chunk.data()),8);require(bool(input),"Cannot read recording WAV header");
        if(std::string(reinterpret_cast<char *>(chunk.data()),4)=="data")return offset+8;
        const auto size=little(chunk.data()+4);offset+=8+size+(size&1);
    }throw std::runtime_error("Recording WAV data section missing");
}
}
void validateRecordingLoop(const RecordingLoopOrigin &loop,unsigned rate){
    require(rate>=8000 && rate<=384000 && std::isfinite(loop.startBeat) && std::isfinite(loop.endBeat) &&
            loop.startBeat>=0 && loop.endBeat>loop.startBeat && loop.endBeat<=1000000 &&
            loop.frames>=2 && loop.frames<=33554432 && loop.firstFrame<=UINT64_MAX-loop.frames,"Invalid audio recording loop");
}
std::filesystem::path recordingJournalPath(const std::filesystem::path &wav){auto result=wav;result+=".cwr.json";return result;}
SNDFILE *createRecordingWav(const std::filesystem::path &path,unsigned rate,unsigned channels){
#ifdef _WIN32
    const int fd=_wopen(path.c_str(),_O_RDWR|_O_CREAT|_O_EXCL|_O_BINARY|_O_NOINHERIT,_S_IREAD|_S_IWRITE);
#else
    const int fd=::open(path.c_str(),O_RDWR|O_CREAT|O_EXCL,0600);
#endif
    require(fd>=0,"Cannot exclusively create recording WAV");SF_INFO info{};info.samplerate=int(rate);info.channels=int(channels);info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *file=sf_open_fd(fd,SFM_WRITE,&info,SF_TRUE);
    if(!file){
#ifdef _WIN32
        _close(fd);
#else
        ::close(fd);
#endif
        std::error_code ec;std::filesystem::remove(path,ec);throw std::runtime_error("Cannot create recording WAV");
    }return file;
}
void validateRecordingPunch(const RecordingPunchOrigin &p,unsigned rate){
    require(rate>=8000 && rate<=384000 && p.playbackStartFrame<=std::uint64_t(rate)*6000000,"Invalid manual Punch recording origin");
}
struct RecordingJournal::Impl {
    std::filesystem::path wav,journal;std::unique_ptr<TakeLock> lock;Json value;bool ready=false;
    Impl(const std::filesystem::path &path,unsigned rate,unsigned channels,std::uint64_t maximum,const RecordingOrigin &origin){
        wav=std::filesystem::absolute(path).lexically_normal();journal=recordingJournalPath(wav);
        require(!std::filesystem::exists(journal),"Recording checkpoint already exists");
        require(std::isfinite(origin.beat) && origin.beat>=0 && origin.beat<=1000000 && (origin.snapshot.empty() || filenameOnly(origin.snapshot)),"Invalid recording origin");
        require(std::isfinite(origin.sourceOffsetSeconds) && origin.sourceOffsetSeconds>=0 && origin.sourceOffsetSeconds<=60 && origin.compensationFrames>=-std::int64_t(rate)*60 && origin.compensationFrames<=std::int64_t(rate)*60,"Invalid recording compensation");
        lock=std::make_unique<TakeLock>(lockPath(journal),true);
        value={{"application","Centweave"},{"version",1},{"encoding","float32-le"},{"file",pathToUtf8(wav.filename())},{"rate",rate},{"channels",channels},{"maximum",maximum},{"beat",origin.beat},{"snapshot",origin.snapshot},{"acknowledged",false},{"closed",false}};
        if(origin.placementSpecified || origin.compensationFrames || origin.sourceOffsetSeconds || origin.loop){value["version"]=2;value["sourceOffsetSeconds"]=origin.sourceOffsetSeconds;value["compensationFrames"]=origin.compensationFrames;}
        require(!(origin.loop && origin.punch),"Loop recording and manual Punch are mutually exclusive");
        if(origin.loop){
            validateRecordingLoop(*origin.loop,rate);
            require(!origin.snapshot.empty(),"Loop recording requires a project snapshot");
            const auto &loop=*origin.loop;value["version"]=3;
            value["loop"]={{"startBeat",loop.startBeat},{"endBeat",loop.endBeat},{"firstFrame",loop.firstFrame},{"frames",loop.frames}};
        }
        if(origin.punch){
            validateRecordingPunch(*origin.punch,rate);require(!origin.snapshot.empty(),"Manual Punch recording requires a project snapshot");
            value["version"]=4;value["sourceOffsetSeconds"]=origin.sourceOffsetSeconds;value["compensationFrames"]=origin.compensationFrames;
            value["punch"]={{"playbackStartFrame",origin.punch->playbackStartFrame}};value["punchBoundaries"]=Json::array();
        }
    }
};
RecordingJournal::RecordingJournal(const std::filesystem::path &p,unsigned rate,unsigned channels,std::uint64_t maximum,const RecordingOrigin &origin):impl_(std::make_unique<Impl>(p,rate,channels,maximum,origin)){}
RecordingJournal::~RecordingJournal()=default;
void RecordingJournal::initialise(){impl_->value["dataOffset"]=dataOffset(impl_->wav);impl_->ready=true;checkpoint(0,0,0,false);}
void RecordingJournal::checkpoint(std::uint64_t confirmed,std::uint64_t captured,std::uint64_t dropped,bool closed,std::span<const std::uint64_t> punchBoundaries,std::uint64_t paddedInput,const std::optional<RecordingDeviceInterruption> &interruption){
    if(!impl_->ready)return;auto &value=impl_->value;value["confirmed"]=confirmed;value["captured"]=captured;value["dropped"]=dropped;value["closed"]=closed;
    if(paddedInput)value["paddedInput"]=paddedInput;
    if(interruption){
        value["deviceInterrupted"]=true;
        if(const auto &captureGap=interruption->captureGap;captureGap){
            auto &gap=value["captureGap"];
            gap["nativeRate"]=captureGap->nativeRate;
            if(captureGap->frames)gap["frames"]=*captureGap->frames;
        }
    }
    if(value.contains("punch")){
        require(punchBoundaries.size()<=1024,"Manual Punch boundary limit exceeded");
        std::uint64_t prior=0;for(auto frame:punchBoundaries){require(frame>=prior && frame<=captured,"Invalid manual Punch boundary");prior=frame;}
        value["punchBoundaries"]=std::vector<std::uint64_t>(punchBoundaries.begin(),punchBoundaries.end());
    }else require(punchBoundaries.empty(),"Unexpected manual Punch boundaries");
    value["updated"]=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();atomicJson(impl_->journal,value);
}
void RecordingJournal::releaseLock(){impl_->lock.reset();}
RecordingTake readRecordingTake(const std::filesystem::path &path){
    const auto j=readJson(path);require(j.at("application")=="Centweave" && (j.at("version")==1 || j.at("version")==2 || j.at("version")==3 || j.at("version")==4) && j.at("encoding")=="float32-le","Unsupported recording checkpoint");
    for(const auto *field:{"rate","channels","confirmed","captured","dropped","dataOffset","maximum"})require(j.at(field).is_number_unsigned(),"Invalid recording checkpoint integer");
    RecordingTake take;take.journal=std::filesystem::absolute(path).lexically_normal();const auto name=j.at("file").get<std::string>(),snapshot=j.value("snapshot",std::string{});
    require(filenameOnly(name) && (snapshot.empty() || filenameOnly(snapshot)),"Invalid recording checkpoint path");take.wav=take.journal.parent_path()/pathFromUtf8(name);
    require(recordingJournalPath(take.wav)==take.journal,"Recording checkpoint filename mismatch");
    if(!snapshot.empty())take.snapshot=take.journal.parent_path()/pathFromUtf8(snapshot);
    require(j.at("rate").get<std::uint64_t>()<=384000 && j.at("channels").get<std::uint64_t>()<=2,"Invalid recording checkpoint values");
    take.rate=j.at("rate").get<unsigned>();take.channels=j.at("channels").get<unsigned>();take.confirmed=j.at("confirmed").get<std::uint64_t>();take.captured=j.at("captured").get<std::uint64_t>();take.dropped=j.at("dropped").get<std::uint64_t>();take.dataOffset=j.at("dataOffset").get<std::uint64_t>();take.beat=j.at("beat").get<double>();take.closed=j.at("closed").get<bool>();take.acknowledged=j.at("acknowledged").get<bool>();
    const auto maximum=j.at("maximum").get<std::uint64_t>();require(take.rate>=8000 && take.rate<=384000 && take.channels>=1 && take.channels<=2 && maximum>0 && maximum<=33554432 && take.confirmed<=take.captured && take.captured<=maximum && take.dataOffset>=44 && take.dataOffset<=1048576 && !(take.dataOffset&1) && std::isfinite(take.beat) && take.beat>=0 && take.beat<=1000000,"Invalid recording checkpoint values");
    if(const auto padded=j.find("paddedInput");padded!=j.end()){
        require(padded->is_number_unsigned(),"Invalid recording input padding count");
        take.paddedInput=padded->get<std::uint64_t>();
        require(take.paddedInput<=take.captured,"Invalid recording input padding count");
    }
    if(j.value("deviceInterrupted",false))take.deviceInterruption.emplace();
    if(const auto gap=j.find("captureGap");gap!=j.end()){
        auto &interruption=take.deviceInterruption.emplace();
        const auto &rate=gap->at("nativeRate");
        require(rate.is_number_unsigned() && rate.get<std::uint64_t>()<=UINT32_MAX,"Invalid device capture rate");
        interruption.captureGap=RecordingCaptureGap{rate.get<unsigned>(),std::nullopt};
        if(const auto frames=gap->find("frames");frames!=gap->end()){
            require(frames->is_number_unsigned(),"Invalid device capture gap");
            interruption.captureGap->frames=frames->get<std::uint64_t>();
        }
    }
    take.placementSpecified=j.at("version")>=2;
    if(take.placementSpecified){
        require(j.at("compensationFrames").is_number_integer() && j.at("compensationFrames").get<double>()>=-double(take.rate)*60 && j.at("compensationFrames").get<double>()<=double(take.rate)*60,"Invalid recording compensation");take.compensationFrames=j.at("compensationFrames").get<std::int64_t>();take.sourceOffsetSeconds=j.at("sourceOffsetSeconds").get<double>();
        require(std::isfinite(take.sourceOffsetSeconds) && take.sourceOffsetSeconds>=0 && take.sourceOffsetSeconds<=60 && take.compensationFrames>=-std::int64_t(take.rate)*60 && take.compensationFrames<=std::int64_t(take.rate)*60,"Invalid recording compensation");
    }else require(!j.contains("compensationFrames") && !j.contains("sourceOffsetSeconds"),"Invalid recording compensation");
    if(j.at("version")==3){
        const auto &loop=j.at("loop");
        require(loop.at("firstFrame").is_number_unsigned() && loop.at("frames").is_number_unsigned() && !snapshot.empty(),"Invalid loop recording checkpoint");
        take.loop=RecordingLoopOrigin{loop.at("startBeat"),loop.at("endBeat"),loop.at("firstFrame"),loop.at("frames")};validateRecordingLoop(*take.loop,take.rate);
    }else require(!j.contains("loop"),"Loop recording requires checkpoint version 3");
    if(j.at("version")==4){
        const auto &origin=j.at("punch");require(!snapshot.empty() && origin.at("playbackStartFrame").is_number_unsigned(),"Invalid manual Punch checkpoint");
        take.punch=RecordingPunchOrigin{origin.at("playbackStartFrame")};validateRecordingPunch(*take.punch,take.rate);
        const auto &boundaries=j.at("punchBoundaries");require(boundaries.is_array() && boundaries.size()<=1024,"Invalid manual Punch boundaries");
        std::uint64_t prior=0;for(const auto &frame:boundaries){require(frame.is_number_unsigned(),"Invalid manual Punch boundary integer");const auto at=frame.get<std::uint64_t>();require(at>=prior && at<=take.captured,"Invalid manual Punch boundary");take.punchBoundaries.push_back(at);prior=at;}
    }else require(!j.contains("punch") && !j.contains("punchBoundaries"),"Manual Punch recording requires checkpoint version 4");
    require(!std::filesystem::is_symlink(std::filesystem::symlink_status(take.wav)),"Recording links are not supported");return take;
}
RecordingScan scanRecordings(const std::filesystem::path &folder,const std::atomic<bool> *cancel){
    RecordingScan result;std::error_code ec;if(!std::filesystem::exists(folder,ec))return result;
    std::size_t visited=0;for(const auto &entry:std::filesystem::directory_iterator(folder)){
        checkCancel(cancel);if(++visited>100000 || result.takes.size()>=256){result.truncated=true;break;}
        if(!pathToUtf8(entry.path().filename()).ends_with(".cwr.json"))continue;
        RecordingTake take;take.journal=entry.path();
        try{take=readRecordingTake(entry.path());if(take.acknowledged)continue;
            try{TakeLock lock(lockPath(take.journal),false);}catch(const std::exception &e){if(std::string(e.what())=="Recording is still active")take.active=true;else throw;}
            if(!std::filesystem::is_regular_file(take.wav))take.error="Recording WAV is missing";
        }catch(const std::exception &e){take.error=e.what();}
        result.takes.push_back(std::move(take));
    }return result;
}
RecoveredRecording recoverRecording(const std::filesystem::path &journal,const std::filesystem::path &destination,const std::atomic<bool> *cancel){
    checkCancel(cancel);const auto absolute=std::filesystem::absolute(journal).lexically_normal();TakeLock lock(lockPath(absolute),true);const auto take=readRecordingTake(absolute);
    require(!take.acknowledged,"Recording has already been acknowledged");const auto target=std::filesystem::absolute(destination).lexically_normal();
    require(target.parent_path()==absolute.parent_path() && target!=take.wav && target!=take.journal && target!=take.snapshot && !std::filesystem::exists(target),"Choose a new recovered WAV in the recording folder");
    const auto bytes=std::filesystem::file_size(take.wav);require(bytes>=take.dataOffset,"Recording data is missing");const auto frames=std::min(take.confirmed,(bytes-take.dataOffset)/(take.channels*4));require(frames>=2,"No checkpointed audio is available");
    std::ifstream input(take.wav,std::ios::binary);input.seekg(std::streamoff(take.dataOffset));require(bool(input),"Cannot read retained recording");
    auto temporary=target;temporary+=".recovering-"+newId();
    auto *file=createRecordingWav(temporary,take.rate,take.channels);
    struct Cleanup {SNDFILE *file;std::filesystem::path path;~Cleanup(){if(file)sf_close(file);std::error_code ec;std::filesystem::remove(path,ec);}} cleanup{file,temporary};
    static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
    std::array<unsigned char,32768> raw{};std::array<float,8192> audio{};
    for(std::uint64_t offset=0;offset<frames;){
        checkCancel(cancel);const auto count=std::min<std::uint64_t>(4096,frames-offset),samples=count*take.channels;
        input.read(reinterpret_cast<char *>(raw.data()),std::streamsize(samples*4));require(bool(input),"Incomplete retained recording read");
        for(std::size_t i=0;i<samples;++i){audio[i]=std::bit_cast<float>(little(raw.data()+i*4));require(std::isfinite(audio[i]),"Retained recording contains invalid samples");}
        require(sf_writef_float(file,audio.data(),sf_count_t(count))==sf_count_t(count),"Recovered WAV write failed");offset+=count;
    }
    sf_write_sync(file);const auto closed=sf_close(file);cleanup.file=nullptr;require(closed==0,"Recovered WAV close failed");checkCancel(cancel);
#ifdef _WIN32
    require(MoveFileW(temporary.c_str(),target.c_str())!=0,"Cannot publish recovered WAV; output may already exist");
#else
    require(::link(temporary.c_str(),target.c_str())==0,"Cannot publish recovered WAV");
#endif
    return {target,frames,take.confirmed-frames,take.beat,take.sourceOffsetSeconds,take.rate,take.compensationFrames,take.loop,take.snapshot,take.punch,take.punchBoundaries};
}
void acknowledgeRecording(const std::filesystem::path &journal){TakeLock lock(lockPath(journal),true);readRecordingTake(journal);auto value=readJson(journal);value["acknowledged"]=true;atomicJson(journal,value);}
}
