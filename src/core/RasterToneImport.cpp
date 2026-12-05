// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/RasterToneImport.h"
#include <bit>
#include <cstdint>
#include <charconv>
#include <cctype>
#include <fstream>
#include <set>
#include <stdexcept>
#include <vector>
namespace cw {
namespace {
[[noreturn]] void invalid(){throw std::invalid_argument("Invalid or unsupported RasterTone tone bank");}
std::uint64_t word(std::string_view data,std::size_t at,unsigned bytes){
    if(at>data.size() || bytes>data.size()-at)invalid();std::uint64_t value=0;for(unsigned i=0;i<bytes;++i)value|=std::uint64_t(static_cast<unsigned char>(data[at+i]))<<(8*i);return value;
}
std::string_view component(std::string_view data){
    if(data.size()<48 || data.substr(0,4)!="VST3" || word(data,4,4)!=1)invalid();
    for(char c:data.substr(8,32))if(!std::isxdigit(static_cast<unsigned char>(c)))invalid();
    const auto pos=word(data,40,8);if(pos<48 || pos>data.size() || data.size()-pos<8 || data.substr(pos,4)!="List")invalid();
    const auto count=word(data,pos+4,4);if(count>64 || count>(data.size()-pos-8)/20)invalid();
    const auto listEnd=pos+8+20*count;std::string_view result;std::vector<std::pair<std::uint64_t,std::uint64_t>> ranges;
    for(unsigned i=0;i<count;++i){const auto at=pos+8+20*i,offset=word(data,at+4,8),size=word(data,at+12,8);
        if(offset<48 || offset>data.size() || size>data.size()-offset || (size && offset<listEnd && offset+size>pos))invalid();
        for(const auto &[a,b]:ranges)if(size && offset<b && offset+size>a)invalid();ranges.emplace_back(offset,offset+size);
        if(data.substr(at,4)=="Comp"){if(!result.empty() || !size)invalid();result=data.substr(offset,size);}
    }
    if(result.empty())invalid();return result;
}
std::string_view xmlAttribute(std::string_view xml){
    std::size_t p=0;auto space=[&]{while(p<xml.size() && std::isspace(static_cast<unsigned char>(xml[p])))++p;};
    if(xml.starts_with("\xef\xbb\xbf"))p=3;space();
    if(xml.substr(p,5)=="<?xml"){const auto end=xml.find("?>",p+5);if(end==xml.npos)invalid();p=end+2;space();}
    // No DTD, entity expansion or external resolution. Read only STATE root attributes.
    if(xml.substr(p,6)!="<STATE" || p+6>=xml.size() || !(std::isspace(static_cast<unsigned char>(xml[p+6])) || xml[p+6]=='>' || xml[p+6]=='/'))invalid();p+=6;
    std::set<std::string_view> names;std::string_view bank;
    while(true){const auto before=p;space();if(p>=xml.size())invalid();if(xml[p]=='>' || xml[p]=='/')break;if(p==before)invalid();
        const auto begin=p;while(p<xml.size() && (std::isalnum(static_cast<unsigned char>(xml[p])) || xml[p]=='_' || xml[p]=='-' || xml[p]==':' || xml[p]=='.'))++p;
        if(p==begin)invalid();const auto name=xml.substr(begin,p-begin);if(!names.insert(name).second)invalid();space();if(p>=xml.size() || xml[p++]!='=')invalid();space();if(p>=xml.size() || (xml[p]!='\'' && xml[p]!='"'))invalid();const char quote=xml[p++];const auto start=p;p=xml.find(quote,p);if(p==xml.npos || xml.substr(start,p-start).find('<')!=xml.npos)invalid();
        if(name=="customToneData")bank=xml.substr(start,p-start);++p;
    }
    if(bank.empty())invalid();if(xml[p]=='/'){if(xml.substr(p,2)!="/>")invalid();p+=2;space();if(p!=xml.size())invalid();}
    else if(xml.find("</STATE>",p+1)==xml.npos)invalid();return bank;
}
RasterToneBank decodeBank(std::string_view encoded){
    const auto dot=encoded.find('.');if(dot==encoded.npos || !dot || dot>5)invalid();std::size_t count=0;const auto parsed=std::from_chars(encoded.data(),encoded.data()+dot,count);if(parsed.ec!=std::errc{} || parsed.ptr!=encoded.data()+dot || (count!=2172 && count!=2188))invalid();
    const auto text=encoded.substr(dot+1);if(text.size()!=(count*8+5)/6)invalid();
    constexpr std::string_view alphabet=".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";
    std::string data(count,'\0');for(std::size_t i=0;i<text.size();++i){const auto value=alphabet.find(text[i]);if(value==alphabet.npos)invalid();for(unsigned bit=0;bit<6;++bit){const auto at=i*6+bit;if(at>=count*8){if(value&(std::uint64_t(1)<<bit))invalid();}else if(value&(std::uint64_t(1)<<bit))data[at/8]=char(static_cast<unsigned char>(data[at/8])|(1u<<(at%8)));}}
    const auto version=word(data,0,4);if((version!=1 && version!=2) || count!=(version==1?2172:2188))invalid();std::size_t p=4;
    auto integer=[&]{const auto v=std::bit_cast<std::int32_t>(std::uint32_t(word(data,p,4)));p+=4;return int(v);};
    auto boolean=[&]{if(p>=data.size() || (data[p]!=0 && data[p]!=1))invalid();return data[p++]!=0;};
    RasterToneBank bank;for(auto &tone:bank){auto table=[&](auto &values){for(auto &v:values){v=std::bit_cast<float>(std::uint32_t(word(data,p,4)));p+=4;}};
        table(tone.waveform);table(tone.pitch);table(tone.volume);tone.waveformType=integer();tone.amplitude=integer();tone.effect=integer();tone.pitchSpeed=integer();tone.pitchDepth=integer();tone.pitchOneShot=boolean();tone.volumeSpeed=integer();tone.volumeDepth=integer();tone.volumeOneShot=boolean();tone.volumeCurveType=version==2?integer():0;
    }
    RasterSettings settings;settings.customTones=bank;
    validateRasterSettings(settings);
    if (usesExpandedRasterParameters(settings)) invalid();
    return bank;
}
}
RasterToneBank parseRasterToneBank(std::string_view data){
    if(data.empty() || data.size()>1024*1024)invalid();
    if(data.starts_with("VST3"))data=component(data);
    if(data.starts_with("VC2!")){const auto length=word(data,4,4);if(!length || data.size()<9 || length>data.size()-9 || data[8+length]!=0)invalid();data=data.substr(8,length);}
    const auto first=data.find_first_not_of(" \r\n\t");if(first==data.npos)invalid();data.remove_prefix(first);
    if(data.starts_with("{")){const auto s=readRasterSettings(std::string(data));if(!s.customTones)invalid();return *s.customTones;}
    return decodeBank(xmlAttribute(data));
}
RasterToneBank importRasterToneBank(const std::filesystem::path &path){
    const auto size=std::filesystem::file_size(path);if(!size || size>1024*1024)invalid();std::ifstream input(path,std::ios::binary);std::string data(std::size_t(size),'\0');input.read(data.data(),std::streamsize(size));if(input.gcount()!=std::streamsize(size) || input.peek()!=std::char_traits<char>::eof())invalid();return parseRasterToneBank(data);
}
}
