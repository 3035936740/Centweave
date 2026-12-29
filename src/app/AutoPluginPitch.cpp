// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "app/AutoPluginPitch.h"
#include "app/PluginPitchCalibration.h"
#include "platform/Process.h"
#include <miniz.h>
#include <cstring>
#include <string_view>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cw::pitchTest {
namespace {
// A separate, disposable process can run all blocks locally. This avoids
// thousands of IPC round trips, and lets playback cancel even a stuck SDK.
// Exchange the patch in transient shared memory. Only the route goes to disk.
constexpr std::size_t recordLimit=16320, snapshotOffset=16384, snapshotLimit=128u*1024*1024;
static_assert(std::atomic_uint::is_always_lock_free && recordLimit%alignof(std::atomic_uint)==0);
static_assert(recordLimit+sizeof(std::atomic_uint)<=snapshotOffset);
// Only the Windows VST2 1.301 build was observed to include volatile
// padding. Identify it on the calibration worker, never in the UI thread.
bool serum1301(const std::filesystem::path &module){
#ifdef _WIN32
    if(pluginFileKind(module)!="vst2" || _wcsicmp(module.stem().c_str(),L"Serum")!=0)return false;
    DWORD ignored=0;
    const auto size=GetFileVersionInfoSizeW(module.c_str(),&ignored);
    if(!size || size>1024*1024)return false;
    std::vector<std::uint8_t> data(size);
    if(!GetFileVersionInfoW(module.c_str(),0,size,data.data()))return false;
    void *p=nullptr;
    UINT bytes=0;
    if(!VerQueryValueW(data.data(),L"\\",&p,&bytes) || !p || bytes<sizeof(VS_FIXEDFILEINFO))return false;
    const auto &v=*static_cast<const VS_FIXEDFILEINFO *>(p);
    return v.dwSignature==VS_FFI_SIGNATURE && v.dwFileVersionMS==0x10003 && v.dwFileVersionLS==1;
#else
    (void)module;
    return false;
#endif
}

// This is a comparison key ONLY. Keep the original native chunk for
// playback, measurement, save and restore. Include the complete auxiliary
// stream, exposed parameters, MPE range and every other byte of the patch.
std::optional<std::string> serumPitchKey(const std::string &state){
    constexpr std::string_view prefix="\"native\":\"";
    const auto at=state.find(prefix);
    if(at==state.npos)return {};
    const auto first=at+prefix.size(),last=state.find('"',first);
    if(last==state.npos || last-first>256*1024)return {};
    try{
        const auto data=decodePluginState(state.substr(first,last-first));
        const auto n=data.size();
        if(n<16 || data[0]!=0x78)return {};
        const auto split=std::size_t(data[n-4])|(std::size_t(data[n-3])<<8)|
            (std::size_t(data[n-2])<<16)|(std::size_t(data[n-1])<<24);
        if(split<8 || split>=n-6 || data[split]!=0x78)return {};
        std::vector<std::uint8_t> record(33868);
        mz_ulong size=mz_ulong(record.size());
        if(mz_uncompress(record.data(),&size,data.data(),mz_ulong(split))!=MZ_OK ||
           size!=record.size() || record[21524]>1 || record[21527]<1 || record[21527]>96)return {};
        for(auto pos:{15879,16391,16903,18834,18835})record[pos]=0;
        for(auto [from,to]:{std::pair{21381,21472},{21476,21524},{21808,21828},{21836,21840}})
            std::fill(record.begin()+from,record.begin()+to,0);
        record.insert(record.end(),data.begin()+split,data.end()-4);
        return state.substr(0,first)+encodePluginState(record)+state.substr(last);
    }catch(const std::exception &){return {};}
}

class ProbeMemory {
    std::size_t size_=0;
    char *view_=nullptr;
#ifdef _WIN32
    HANDLE mapping_=nullptr;
#else
    std::string name_;
#endif
public:
    ProbeMemory(const ProbeMemory &)=delete;
    ProbeMemory &operator=(const ProbeMemory &)=delete;
    ProbeMemory(const std::string &key,std::size_t bytes,bool owner) {
        if(key.size()!=32 || key.find_first_not_of("0123456789abcdef")!=key.npos ||
           !bytes || bytes>snapshotLimit)return;
        size_=snapshotOffset+bytes;
#ifdef _WIN32
        const auto name=L"Local\\CWAutoPitch-"+std::wstring(key.begin(),key.end());
        if(owner){
            mapping_=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,DWORD(size_),name.c_str());
            if(!mapping_ || GetLastError()==ERROR_ALREADY_EXISTS)return;
        }else mapping_=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name.c_str());
        if(mapping_)view_=static_cast<char *>(MapViewOfFile(mapping_,FILE_MAP_ALL_ACCESS,0,0,size_));
#else
        // Short enough for macOS shm_open. Only the creating user has access.
        const auto name="/cwp"+key.substr(0,24);
        const int fd=shm_open(name.c_str(),owner?O_RDWR|O_CREAT|O_EXCL:O_RDWR,0600);
        if(fd<0)return;
        if(owner)name_=name;
        struct stat meta{};
        if((!owner || ftruncate(fd,off_t(size_))==0) && fstat(fd,&meta)==0 && meta.st_size==off_t(size_)){
            auto *p=mmap(nullptr,size_,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
            if(p!=MAP_FAILED)view_=static_cast<char *>(p);
        }
        close(fd);
#endif
    }
    ~ProbeMemory(){
#ifdef _WIN32
        if(view_)UnmapViewOfFile(view_);
        if(mapping_)CloseHandle(mapping_);
#else
        if(view_)munmap(view_,size_);
        if(!name_.empty())shm_unlink(name_.c_str());
#endif
    }
    explicit operator bool() const {return view_!=nullptr;}
    std::atomic_uint *meter() const {return reinterpret_cast<std::atomic_uint *>(view_+recordLimit);}
    char *snapshot() const {return view_+snapshotOffset;}
    bool write(const std::string &record) const {
        if(record.empty() || record.size()>=recordLimit)return false;
        std::memcpy(view_,record.c_str(),record.size()+1);
        return true;
    }
    std::string read() const {
        const auto *end=static_cast<const char *>(std::memchr(view_,0,recordLimit));
        return end ? std::string(view_,std::size_t(end-view_)) : std::string{};
    }
};

// Automatic changes must be both accurate and polyphonic. A noisy patch,
// monophonic preset, missing notes or unstable bend is not a recommendation.
bool accurate(const Test &test){
    const auto &s=test.summary;
    return s.valid==test.readings.size() && s.valid && s.p95<=1.75 &&
           std::abs(s.worst)<=3 && verifiedChords(test);
}
std::string decide(const std::filesystem::path &path,int index,const std::string &origin,std::atomic_uint *meter){
    Progress progress;
    progress.meter=meter;
    progress.report(1);
    Calibration c;
    // The measurement plays at most three simultaneous notes. Construct
    // just these copies here, then prepare the full live pool separately.
    HostPitchConfig cfg;
    cfg.voices=2;
    const auto test=calibrate(makeTest(440,TuningScale{},12),c,progress,{},path,index,origin,{},cfg,false,nullptr,nullptr,true);
    if(c.comparison && accurate(*c.comparison)){
        if(c.repair==Repair::Host && c.hostProposal){
            auto verified=*c.hostProposal;
            verified.voices=HostPitchConfig{}.voices;
            return "H"+pluginStateWithHostPitch("",verified);
        }
        const auto record=cacheRecord(c.repair,c.proposal);
        if(!record.empty())return "R"+record;
    }
    if(c.current.matched() && !c.orderSensitive && !c.dynamicConflict && accurate(test))return "N";
    return {};
}

// Never deserialize a stored native chunk, a program change or a cached
// parameter list. Map only canonical host-owned routing fields onto origin.
AutoResult decode(const std::string &record,const std::string &origin){
    if(record=="N")return {AutoRoute::Native,false,origin};
    try{
        if(record.starts_with("H")){
            const auto cfg=pluginHostPitch(record.substr(1));
            if(cfg && cfg->mode==HostPitchMode::Resample && cfg->voices==HostPitchConfig{}.voices &&
               cfg->keyOffsets==HostPitchConfig{}.keyOffsets && record=="H"+pluginStateWithHostPitch("",*cfg))
                return {AutoRoute::Host,false,pluginStateWithHostPitch(origin,*cfg)};
        }else if(record.starts_with("R")){
            const bool keys=record.size()>1 && record[1]==char('A'+int(Repair::PerKey));
            const auto repair=cachedProposal(record.substr(1),origin,keys);
            if(repair && repair->first!=Repair::None && record=="R"+cacheRecord(repair->first,repair->second))
                return {AutoRoute::Adjusted,false,repair->second};
        }
    }catch(const std::exception &){}
    return {};
}
} // namespace

void AutoResult::identifyPatchFormat(const std::filesystem::path &plugin){
    serumPadding=serum1301(plugin);
}

bool AutoResult::samePatch(const std::string &tested,const std::string &live) const {
    if(tested==live)return true;
    if(!serumPadding)return false;
    const auto key=serumPitchKey(tested);
    return key && key==serumPitchKey(live);
}

int automaticPitchChild(const std::filesystem::path &plugin,const std::string &key,std::size_t bytes,int index){
    try{
#ifdef _WIN32
        SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
        SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);
#else
        setpriority(PRIO_PROCESS,0,10);
#endif
        ProbeMemory memory(key,bytes,false);
        if(!memory || index<0 || pluginFileKind(plugin).empty())return 2;
        const std::string state(memory.snapshot(),bytes);
        if(!pluginStateHasParameterSnapshot(state))return 2;
        return memory.write(decide(plugin,index,state,memory.meter())) ? 0 : 1;
    }catch(...){return 1;}
}

AutoResult automaticPitch(const std::filesystem::path &executable,const std::filesystem::path &cache,
                          const std::filesystem::path &plugin,int index,const std::string &state,
                          double rate,AutoProgress &progress){
    if(progress.cancel.load() || !pluginStateHasParameterSnapshot(state) || state.size()>snapshotLimit ||
       state.find("\"pending\":true")!=state.npos || !(rate>=8000 && rate<=384000))return {};
    const auto signature=pluginModuleSignature(plugin);
    if(!signature)return {};
    // A recheck starts with the patch's own tuning. Do not compound an
    // earlier host correction or make it part of the patch identity.
    auto origin=pluginStateWithHostPitch(state,{});
    if(pluginPitchAdjustment(origin)!=PluginPitchAdjustment{})origin=pluginStateWithoutPitchAdjustment(origin);
    const auto test=makeTest(440,TuningScale{},12);
    const auto stable=serum1301(signature->binary)?serumPitchKey(origin):std::nullopt;
    const PitchCache routes(cache,plugin,index,stable?*stable:origin,test,false,progress,rate);
    if(progress.cancel.load())return {};
    if(auto hit=decode(routes.read(),origin);hit.route!=AutoRoute::Unknown){
        if(progress.cancel.load() || pluginModuleSignature(plugin)!=signature)return {};
        hit.cached=true;
        hit.serumPadding=stable.has_value();
        return hit;
    }
    const auto id=newId();
    auto memory=std::make_shared<ProbeMemory>(id,origin.size(),true);
    if(!*memory)return {};
    std::memcpy(memory->snapshot(),origin.data(),origin.size());
    if(progress.cancel.load())return {};
    progress.percent={memory,std::construct_at(memory->meter(),0u)};
    progress.completed.store(1);
    const auto run=runProcess(executable,{"--auto-plugin-pitch",pathToUtf8(plugin),id,
                              std::to_string(origin.size()),std::to_string(index)},180000,&progress.cancel);
    if(!run.started || run.exitCode || run.cancelled || run.timedOut ||
       progress.cancel.load() || pluginModuleSignature(plugin)!=signature)return {};
    const auto record=memory->read();
    auto result=decode(record,origin);
    result.serumPadding=stable.has_value();
    if(result.route!=AutoRoute::Unknown && !progress.cancel.load())routes.write(record);
    return result;
}
} // namespace cw::pitchTest
