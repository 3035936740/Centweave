// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2AssetIdentity.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fluidsynth.h>
#include <new>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <vector>
namespace cw {
struct Sf2AssetContent {
    std::vector<char> bytes;
    std::string loaderName;
};
namespace {
struct MemorySf2File {
    const Sf2AssetContent &content;
    fluid_long_long_t position = 0;

    fluid_long_long_t size() const noexcept {
        return static_cast<fluid_long_long_t>(content.bytes.size());
    }
};

thread_local const Sf2AssetContent *loadingSf2 = nullptr;
std::mutex fluidSampleCacheMutex;

void *openMemorySf2(const char *name) noexcept {
    return loadingSf2 && loadingSf2->loaderName == name ?
        new (std::nothrow) MemorySf2File{*loadingSf2} : nullptr;
}

int readMemorySf2(void *destination,fluid_long_long_t bytes,void *handle) noexcept {
    auto &file = *static_cast<MemorySf2File *>(handle);
    if (bytes < 0 || bytes > file.size()-file.position) return FLUID_FAILED;
    if (bytes) std::memcpy(destination,file.content.bytes.data()+file.position,static_cast<std::size_t>(bytes));
    file.position += bytes;
    return FLUID_OK;
}

int seekMemorySf2(void *handle,fluid_long_long_t offset,int origin) noexcept {
    auto &file = *static_cast<MemorySf2File *>(handle);
    const auto base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? file.position :
                      origin == SEEK_END ? file.size() : -1;
    if (base < 0 || offset < -base || offset > file.size()-base) return FLUID_FAILED;
    file.position = base + offset;
    return FLUID_OK;
}

fluid_long_long_t tellMemorySf2(void *handle) noexcept {
    return static_cast<MemorySf2File *>(handle)->position;
}

int closeMemorySf2(void *handle) noexcept {
    delete static_cast<MemorySf2File *>(handle);
    return FLUID_OK;
}

std::vector<char> read(const std::filesystem::path &path){
    const auto size=std::filesystem::file_size(path);
    if(size>std::uintmax_t(std::numeric_limits<std::streamsize>::max()) || size>std::vector<char>{}.max_size())
        throw std::runtime_error("SoundFont exceeds content identity limits");
    std::ifstream in(path,std::ios::binary);
    if(!in)throw std::runtime_error("Cannot read SoundFont contents");
    std::vector<char> data(static_cast<std::size_t>(size));
    if(size)in.read(data.data(),static_cast<std::streamsize>(size));
    if(!in || in.peek()!=std::char_traits<char>::eof() || in.bad())
        throw std::runtime_error("SoundFont changed or failed while reading contents");
    return data;
}
}
Sf2AssetIdentity identifySf2Asset(const std::filesystem::path &path){
    static std::mutex mutex;
    static std::unordered_map<std::size_t,std::vector<std::weak_ptr<const Sf2AssetContent>>> pool;
    static std::unordered_map<std::filesystem::path,std::weak_ptr<const Sf2AssetContent>> byPath;
    const auto resolved = std::filesystem::absolute(path).lexically_normal();
    Sf2AssetIdentity samePath;
    {
        const std::lock_guard guard(mutex);
        if (const auto cached=byPath.find(resolved);cached!=byPath.end()) samePath=cached->second.lock();
    }
    // Still compare the exact bytes. Size and timestamp alone can miss a
    // rewritten sample bank. A match avoids a second whole-file allocation.
    if (samePath && matchesSf2Asset(path,samePath)) return samePath;
    auto bytes=read(path);
    const std::lock_guard guard(mutex);
    std::erase_if(byPath,[](const auto &entry) {return entry.second.expired();});
    // A replacement bank often has a new byte length. Sweeping just that
    // length would retain old weak control blocks and buckets indefinitely.
    for(auto it=pool.begin();it!=pool.end();){
        std::erase_if(it->second,[](const auto &asset){return asset.expired();});
        if(it->second.empty())it=pool.erase(it);
        else ++it;
    }
    auto &candidates=pool[bytes.size()];Sf2AssetIdentity match;
    for(const auto &candidate:candidates){
        if(auto content=candidate.lock();content && content->bytes==bytes){
            match=std::move(content);
            break;
        }
    }
    if(match) {
        byPath[resolved]=match;
        return match;
    }
    static unsigned long long nextLoaderId = 0;
    auto content=std::make_shared<Sf2AssetContent>();
    content->bytes=std::move(bytes);
    content->loaderName="centweave-memory-sf2:"+std::to_string(++nextLoaderId);
    candidates.push_back(content);
    byPath[resolved]=content;
    return content;
}
int loadSf2Asset(fluid_synth_t *synth,fluid_settings_t *settings,const Sf2AssetIdentity &identity) {
    // Default SoundFont loading is synchronous with dynamic sample loading off.
    // Equal content gets one cache key across synths, including path aliases.
    const std::lock_guard lock(fluidSampleCacheMutex);
    auto *loader = new_fluid_defsfloader(settings);
    if (!loader) return FLUID_FAILED;
    if (fluid_sfloader_set_callbacks(loader,openMemorySf2,readMemorySf2,seekMemorySf2,
                                    tellMemorySf2,closeMemorySf2) != FLUID_OK) {
        delete_fluid_sfloader(loader);
        return FLUID_FAILED;
    }
    fluid_synth_add_sfloader(synth,loader);
    loadingSf2 = identity.get();
    const int id = fluid_synth_sfload(synth,identity->loaderName.c_str(),0);
    loadingSf2 = nullptr;
    return id;
}

void deleteSf2Synth(fluid_synth_t *synth) noexcept {
    // The sample cache can release its last allocation during synth teardown.
    const std::lock_guard lock(fluidSampleCacheMutex);
    delete_fluid_synth(synth);
}

bool matchesSf2Asset(const std::filesystem::path &path,const Sf2AssetIdentity &identity){
    if(!identity || std::filesystem::file_size(path)!=identity->bytes.size())return false;
    std::ifstream stream(path,std::ios::binary);
    if(!stream)throw std::runtime_error("Cannot read SoundFont contents");
    // The snapshot already owns the bank. Compare it in chunks while FluidSynth
    // is loaded, so a large SoundFont never needs a second whole-file buffer here.
    std::array<char,64*1024> block;
    for(std::size_t offset=0;offset<identity->bytes.size();){
        const auto count=std::min(block.size(),identity->bytes.size()-offset);
        if(!stream.read(block.data(),static_cast<std::streamsize>(count)))
            throw std::runtime_error("SoundFont changed or failed while reading contents");
        if(!std::equal(block.data(),block.data()+count,identity->bytes.data()+offset))return false;
        offset+=count;
    }
    return stream.peek()==std::char_traits<char>::eof() && !stream.bad();
}
}
