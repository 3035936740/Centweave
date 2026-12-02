// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2AssetIdentity.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include <algorithm>
#include <array>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>
namespace {
void check(bool ok,const char *text){if(!ok)throw std::runtime_error(text);}
void write(const std::filesystem::path &p,const std::vector<char> &data){
    std::ofstream out(p,std::ios::binary|std::ios::trunc);out.write(data.data(),std::streamsize(data.size()));check(bool(out),"Identity fixture write failed");
}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected SF2 and output folder");const auto root=cw::pathFromUtf8(argv[2]);std::filesystem::create_directories(root);
    const auto original=cw::pathFromUtf8(argv[1]),a=root/"a.sf2",b=root/"b.sf2";
    std::filesystem::copy_file(original,a,std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(original,b,std::filesystem::copy_options::overwrite_existing);
    auto first=cw::identifySf2Asset(a),second=cw::identifySf2Asset(b);
    check(first==second,"Identical bytes at different paths got different identity");
    std::vector<std::future<cw::Sf2AssetIdentity>> jobs;
    for(int i=0;i<8;++i)jobs.push_back(std::async(std::launch::async,[&]{return cw::identifySf2Asset(b);}));
    for(auto &job:jobs)check(job.get()==first,"Concurrent equal assets were not canonicalized");
    auto stamp=std::filesystem::last_write_time(a);std::ifstream in(a,std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)),{});in.close();
    const std::array<char,4> tag{'s','m','p','l'};auto found=std::search(bytes.begin(),bytes.end(),tag.begin(),tag.end());
    check(found!=bytes.end() && bytes.end()-found>264,"Calibrated sample chunk missing");
    cw::Sf2Instrument before(a,48000),copy(b,48000);
    check(before.sameSoundFontContent(copy),"Loaded identical assets not recognized");
    found[264]^=1;write(a,bytes);std::filesystem::last_write_time(a,stamp);
    check(std::filesystem::file_size(a)==std::filesystem::file_size(b) && std::filesystem::last_write_time(a)==stamp,"Metadata fixture not preserved");
    auto changed=cw::identifySf2Asset(a);
    check(changed!=first && !cw::matchesSf2Asset(a,first),"Same-size/time changed samples accepted as same content");
    cw::Sf2Instrument after(a,48000);
    check(!before.sameSoundFontContent(after) && before.sameSoundFontContent(copy),"Loaded content identity changed with pathname");
    check(cw::matchesSf2Asset(b,first),"Original immutable identity was mutated");
    const auto unique=root/"unique.bin";write(unique,{'x','y','z'});
    std::weak_ptr<const cw::Sf2AssetContent> weak;
    {auto identity=cw::identifySf2Asset(unique);weak=identity;}
    check(weak.expired(),"Unused complete asset bytes retained by global pool");
    const auto empty=root/"empty.bin";write(empty,{});auto emptyId=cw::identifySf2Asset(empty);
    check(cw::matchesSf2Asset(empty,emptyId),"Empty file identity failed");
    bool failed=false;try{cw::identifySf2Asset(root/"missing.bin");}catch(const std::exception &){failed=true;}
    check(failed,"Missing content accepted");
    std::cout<<"PASS SF2 exact asset identity: complete-byte equality, alternate paths, 8 concurrent loads, modified samples with identical size/time, immutable loaded identities, weak pool reclamation, empty and missing input\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
