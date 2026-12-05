// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2AssetIdentity.h"
#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <vector>
namespace cw {
struct Sf2AssetContent {std::vector<char> bytes;};
namespace {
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
    auto bytes=read(path);
    static std::mutex mutex;
    static std::unordered_map<std::size_t,std::vector<std::weak_ptr<const Sf2AssetContent>>> pool;
    std::lock_guard guard(mutex);
    auto &candidates=pool[bytes.size()];Sf2AssetIdentity match;
    for(auto i=candidates.begin();i!=candidates.end();){
        if(auto content=i->lock()){
            if(!match && content->bytes==bytes)match=std::move(content);
            ++i;
        }else i=candidates.erase(i);
    }
    if(match)return match;
    auto content=std::make_shared<Sf2AssetContent>();content->bytes=std::move(bytes);
    candidates.push_back(content);return content;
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
