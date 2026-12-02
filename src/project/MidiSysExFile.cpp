// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiSysExInbox.h"
#include "core/Model.h"
#include <algorithm>
#include <fstream>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
namespace cw {
void MidiSysExInbox::save(const std::filesystem::path &path) const {
    if(messages_.empty())throw std::runtime_error("No received SysEx to save");
    for(const auto &m:messages_)validate(m);
    auto temporary=path;temporary+=".centweave-"+newId()+".tmp";
    struct Cleanup {
        const std::filesystem::path &path;
        ~Cleanup(){std::error_code ec;std::filesystem::remove(path,ec);}
    } cleanup{temporary};
    std::ofstream out(temporary,std::ios::binary|std::ios::trunc);
    if(!out)throw std::runtime_error("Cannot open SysEx output file");
    for(const auto &m:messages_)out.write(reinterpret_cast<const char*>(m.bytes.data()),m.size);
    out.close();
    if(!out)throw std::runtime_error("Cannot write complete SysEx output file");
    {
        std::ifstream check(temporary,std::ios::binary);
        std::array<char,MidiSysExMessage::maximumBytes> bytes;
        for(const auto &m:messages_){
            check.read(bytes.data(),m.size);
            if(!check || !std::equal(m.bytes.begin(),m.bytes.begin()+m.size,
                reinterpret_cast<const std::uint8_t*>(bytes.data())))
                throw std::runtime_error("Cannot verify SysEx output; original file preserved");
        }
        if(check.peek()!=std::char_traits<char>::eof())
            throw std::runtime_error("Cannot verify SysEx output; original file preserved");
    }
#ifdef _WIN32
    if(!MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot replace SysEx output; original file preserved");
#else
    std::filesystem::rename(temporary,path);
#endif
}
} // namespace cw
