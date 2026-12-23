// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/RasterSettings.h"
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <string>
namespace cw::raster_fixture {
// Optional files for reference comparisons in the host tests only.
inline std::filesystem::path externalInstrument() {
    if(const char *path=std::getenv("CW_TEST_RASTERTONE_VST3"))return std::filesystem::u8path(path);
#ifdef _WIN32
    if(const char *root=std::getenv("CommonProgramFiles"))
        return std::filesystem::path(root)/"VST3"/"RasterTone.vst3";
#endif
    return {};
}
inline std::filesystem::path externalSfx() {
    if(const char *path=std::getenv("CW_TEST_RASTERTONE_SFX"))return std::filesystem::u8path(path);
    return {};
}
inline void append(std::string &s,std::uint64_t value,unsigned bytes){for(unsigned i=0;i<bytes;++i)s+=char((value>>(8*i))&255);}
inline std::string encoded(const RasterToneBank &bank,int version=2){
    std::string bytes;append(bytes,version,4);
    for(const auto &t:bank){for(float f:t.waveform)append(bytes,std::bit_cast<std::uint32_t>(f),4);for(float f:t.pitch)append(bytes,std::bit_cast<std::uint32_t>(f),4);for(float f:t.volume)append(bytes,std::bit_cast<std::uint32_t>(f),4);
        append(bytes,t.waveformType,4);append(bytes,t.amplitude,4);append(bytes,t.effect,4);append(bytes,t.pitchSpeed,4);append(bytes,t.pitchDepth,4);append(bytes,t.pitchOneShot,1);append(bytes,t.volumeSpeed,4);append(bytes,t.volumeDepth,4);append(bytes,t.volumeOneShot,1);if(version==2)append(bytes,t.volumeCurveType,4);
    }
    constexpr char alphabet[]=".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";std::string result=std::to_string(bytes.size())+".";
    unsigned value=0,bits=0;for(unsigned char byte:bytes){value|=unsigned(byte)<<bits;bits+=8;while(bits>=6){result+=alphabet[value&63];value>>=6;bits-=6;}}if(bits)result+=alphabet[value&63];return result;
}
inline std::string xml(const RasterToneBank &bank,int version=2){return "<?xml version=\"1.0\"?><STATE customToneData=\""+encoded(bank,version)+"\"><PARAM id=\"gain\" value=\"5\"/></STATE>";}
inline std::string native(std::string_view xml){std::string result="VC2!";append(result,xml.size(),4);result+=xml;result+='\0';return result;}
inline std::string preset(std::string_view data){std::string result="VST3";append(result,1,4);result+=std::string(32,'0');append(result,48+data.size(),8);result+=data;result+="List";append(result,1,4);result+="Comp";append(result,48,8);append(result,data.size(),8);return result;}
}
