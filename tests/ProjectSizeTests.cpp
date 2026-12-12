// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/ProjectIO.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
int main(int argc,char **argv){try{
    if(argc!=2)throw std::runtime_error("Output directory required");
    const auto output=std::filesystem::absolute(argv[1]);std::filesystem::create_directories(output);
    const auto file=output/"valid.cwv";cw::Document document;cw::saveProject(document,file);
    if(cw::loadProject(file)!=document)throw std::runtime_error("Ordinary archive changed");
    std::ifstream input(file,std::ios::binary);std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(input)),{});
    input.close();
    const auto partial=output/"partial.cwv";
    for(const auto size:{std::size_t{0},bytes.size()/2}){
        {std::ofstream stream(partial,std::ios::binary);stream.write(reinterpret_cast<const char*>(bytes.data()),size);}
        bool rejected=false;
        try{cw::loadProject(partial);}catch(const std::runtime_error &){rejected=true;}
        if(!rejected)throw std::runtime_error("Incomplete project was accepted");
    }
    // A directory at the temporary path makes the write fail before replacement.
    const auto blocked=output/"blocked.cwv";
    std::filesystem::copy_file(file,blocked,std::filesystem::copy_options::overwrite_existing);
    std::filesystem::create_directories(output/"blocked.cwv.tmp");
    bool failed=false;
    try{cw::saveProject(document,blocked);}catch(const std::runtime_error &){failed=true;}
    if(!failed || cw::loadProject(blocked)!=document)throw std::runtime_error("Failed write lost original project");
    bool patched=false;
    for(std::size_t at=0;at+46<=bytes.size();++at){
        if(bytes[at]!=0x50 || bytes[at+1]!=0x4b || bytes[at+2]!=1 || bytes[at+3]!=2)continue;
        const auto length=unsigned(bytes[at+28])|(unsigned(bytes[at+29])<<8);
        if(at+46+length>bytes.size())continue;
        const std::string name(bytes.begin()+at+46,bytes.begin()+at+46+length);
        if(name!="document.json")continue;
        // A tiny, valid ZIP advertising a 512 MiB document. It must be rejected
        // from metadata, before allocation/decompression, rather than by CRC.
        bytes[at+24]=bytes[at+25]=bytes[at+26]=0;bytes[at+27]=0x20;patched=true;break;
    }
    if(!patched)throw std::runtime_error("Document central-directory entry missing");
    const auto bad=output/"oversized-document.cwv";{std::ofstream stream(bad,std::ios::binary);stream.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());}
    bool rejected=false;try{cw::loadProject(bad);}catch(const std::exception &e){rejected=std::string(e.what())=="Missing or oversized document";}
    if(!rejected)throw std::runtime_error("Advertised oversized document was not rejected before extraction");
    std::cout<<"PASS ordinary project roundtrip and pre-extraction oversized-document rejection using a tiny ZIP fixture\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
