// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/LatencyProfile.h"
#include "core/Model.h"
#include "core/SettingsFileWriteLock.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <algorithm>
#include <stdexcept>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif
namespace cw {
namespace {
void validate(const LatencyProfile &p){const auto &d=p.device;
    if(d.input.empty() || d.output.empty() || d.input.size()>8192 || d.output.size()>8192 || d.inputName.size()>4096 || d.outputName.size()>4096 || d.rate<8000 || d.rate>384000 || d.inputRate<8000 || d.inputRate>384000 || d.outputRate<8000 || d.outputRate>384000 || d.channels<1 || d.channels>2 || d.requestedBuffer<32 || d.requestedBuffer>8192 || d.actualBuffer<1 || d.actualBuffer>65536 || p.advanceFrames< -std::int64_t(d.rate)*2 || p.advanceFrames>std::int64_t(d.rate)*2 || (p.measured && p.advanceFrames<0))throw std::runtime_error("Invalid recording latency profile");
}
constexpr std::size_t maxFileSize=1024*1024;
constexpr std::size_t maxProfiles=32;
LatencyProfile decodeProfile(const nlohmann::json &j){
    LatencyProfile p;auto &d=p.device;const auto &k=j.at("device");d.input=k.at("input");d.output=k.at("output");d.inputName=k.at("inputName");d.outputName=k.at("outputName");
    auto read=[&](const char *s){if(!k.at(s).is_number_unsigned() || k.at(s).get<std::uint64_t>()>1000000)throw std::runtime_error("Invalid recording latency profile");return k.at(s).get<unsigned>();};
    d.rate=read("rate");d.channels=read("channels");d.requestedBuffer=read("requestedBuffer");d.actualBuffer=read("actualBuffer");d.inputRate=read("inputRate");d.outputRate=read("outputRate");
    if(!j.at("advanceFrames").is_number_integer() || j.at("advanceFrames").get<double>() < -double(d.rate)*2 || j.at("advanceFrames").get<double>()>double(d.rate)*2)throw std::runtime_error("Invalid recording latency profile");
    p.advanceFrames=j.at("advanceFrames").get<std::int64_t>();p.measured=j.at("measured");p.enabled=j.at("enabled");validate(p);return p;
}
nlohmann::json encodeProfile(const LatencyProfile &p) {
    validate(p);
    const auto &d=p.device;
    return {{"advanceFrames",p.advanceFrames},{"measured",p.measured},{"enabled",p.enabled},
            {"device",{{"input",d.input},{"output",d.output},{"inputName",d.inputName},
                       {"outputName",d.outputName},{"rate",d.rate},{"channels",d.channels},
                       {"requestedBuffer",d.requestedBuffer},{"actualBuffer",d.actualBuffer},
                       {"inputRate",d.inputRate},{"outputRate",d.outputRate}}}};
}
}
const LatencyProfile *findLatencyProfile(const LatencyProfiles &profiles,const LatencyDeviceKey &key) noexcept {
    const auto found=std::find_if(profiles.begin(),profiles.end(),
                                  [&](const auto &profile){return profile.device.matchesConfiguration(key);});
    return found == profiles.end() ? nullptr : &*found;
}
LatencyProfiles loadLatencyProfiles(const std::filesystem::path &path){
    const auto size=std::filesystem::file_size(path);
    if(size>maxFileSize)throw std::runtime_error("Recording latency profile is too large");
    std::ifstream file(path,std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size),'\0');
    if(!file.read(bytes.data(),bytes.size()) || file.peek()!=std::char_traits<char>::eof() || file.bad())
        throw std::runtime_error("Cannot read recording latency profile");
    const auto j=nlohmann::json::parse(bytes);
    if(j.at("version")==1)return {decodeProfile(j)};
    if(j.at("version")!=2)throw std::runtime_error("Unsupported recording latency profile");
    const auto &entries=j.at("profiles");
    if(!entries.is_array() || entries.size()>maxProfiles)throw std::runtime_error("Invalid recording latency profile");
    LatencyProfiles profiles;
    for(const auto &entry:entries){
        auto profile=decodeProfile(entry);
        if(findLatencyProfile(profiles,profile.device))throw std::runtime_error("Invalid recording latency profile");
        profiles.push_back(std::move(profile));
    }
    return profiles;
}
namespace {
void updateLatencyProfiles(const std::filesystem::path &path,LatencyProfiles &profiles,
                           const LatencyDeviceKey &key, const auto &update){
    const SettingsFileWriteLock lock(path,"Cannot save recording latency profile",
                                     "Recording latency profiles are being saved in another window. Try again.");
    auto next=std::filesystem::exists(path) ? loadLatencyProfiles(path) : LatencyProfiles{};
    const auto *existing=findLatencyProfile(next,key);
    update(next,existing);
    if(next.size()>maxProfiles)throw std::runtime_error("Recording latency profile is too large");
    auto entries=nlohmann::json::array();
    for(const auto &value:next) entries.push_back(encodeProfile(value));
    const auto bytes=nlohmann::json{{"version",2},{"profiles",std::move(entries)}}.dump(2);
    if(bytes.size()>maxFileSize)throw std::runtime_error("Recording latency profile is too large");
    auto temp=path;temp+=".pending-"+newId();
#ifdef _WIN32
    const int fd=_wopen(temp.c_str(),_O_WRONLY|_O_CREAT|_O_EXCL|_O_BINARY|_O_NOINHERIT,_S_IREAD|_S_IWRITE);
    if(fd<0)throw std::runtime_error("Cannot create recording latency profile");
    bool ok=_write(fd,bytes.data(),unsigned(bytes.size()))==int(bytes.size());ok=(_commit(fd)==0)&&ok;ok=(_close(fd)==0)&&ok;
    if(ok)ok=MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
#else
    const int fd=open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);if(fd<0)throw std::runtime_error("Cannot create recording latency profile");
    bool ok=write(fd,bytes.data(),bytes.size())==ssize_t(bytes.size());ok=(fsync(fd)==0)&&ok;ok=(close(fd)==0)&&ok;if(ok){std::error_code ec;std::filesystem::rename(temp,path,ec);ok=!ec;}
#endif
    if(!ok){std::error_code ec;std::filesystem::remove(temp,ec);throw std::runtime_error("Cannot save recording latency profile");}
    profiles.swap(next);
}
}
void saveLatencyProfile(const std::filesystem::path &path,LatencyProfiles &profiles,LatencyProfile profile){
    updateLatencyProfiles(path,profiles,profile.device,[&](auto &next,const auto *existing){
        if(existing)next[std::size_t(existing-next.data())]=std::move(profile);
        else next.push_back(std::move(profile));
    });
}
void setLatencyProfileEnabled(const std::filesystem::path &path,LatencyProfiles &profiles,
                              const LatencyDeviceKey &key,bool enabled){
    updateLatencyProfiles(path,profiles,key,[&](auto &next,const auto *existing){
        if(!existing)throw std::runtime_error("Cannot save recording latency profile");
        next[std::size_t(existing-next.data())].enabled=enabled;
    });
}
}
