// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiSysExData.h"
#include <string>
#include <vector>
#include <stdexcept>
namespace cw {
// Project worker/GUI only. Hex keeps finite message bounds visible before allocation.
inline std::string encodeSysEx(std::span<const std::uint8_t> bytes){
    if(!validMidiSysExData(bytes))throw std::invalid_argument("Invalid project SysEx bytes");
    constexpr char digits[]="0123456789abcdef";std::string text(bytes.size()*2,'0');
    for(unsigned i=0;i<bytes.size();++i){text[i*2]=digits[bytes[i]>>4];text[i*2+1]=digits[bytes[i]&15];}return text;
}
inline std::vector<std::uint8_t> decodeSysEx(const std::string &text,std::size_t &remaining){
    if(text.size()<6 || text.size()>maxMidiSysExBytes*2 || text.size()%2 || text.size()/2>remaining)throw std::invalid_argument("Invalid project SysEx size");
    auto hex=[](char c)->unsigned{if(c>='0' && c<='9')return c-'0';if(c>='a' && c<='f')return c-'a'+10;if(c>='A' && c<='F')return c-'A'+10;throw std::invalid_argument("Invalid project SysEx hex");};
    std::vector<std::uint8_t> bytes(text.size()/2);
    for(unsigned i=0;i<bytes.size();++i)bytes[i]=std::uint8_t((hex(text[i*2])<<4)|hex(text[i*2+1]));
    if(!validMidiSysExData(bytes))throw std::invalid_argument("Invalid project SysEx bytes");
    remaining-=bytes.size();return bytes;
}
} // namespace cw
