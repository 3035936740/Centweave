// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/Paths.h"
#include "plugins/PluginModuleSignature.h"
#include "analysis/PluginPitchTest.h"
#include "plugins/PluginHost.h"
#include "core/PluginFormat.h"
#include <fstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace cw::pitchTest {
// Only the isolated calibration worker touches this directory. Never put
// native state, parameter values, project names or plugin paths on disk.
class PitchCache {
    std::filesystem::path file_;
    std::string key_;
#ifdef _WIN32
    struct Digest {
        BCRYPT_ALG_HANDLE algorithm=nullptr;
        BCRYPT_HASH_HANDLE hash=nullptr;
        Digest() {
            if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0)
                BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0);
        }
        Digest(const Digest &)=delete;
        ~Digest(){
            if(hash)BCryptDestroyHash(hash);
            if(algorithm)BCryptCloseAlgorithmProvider(algorithm,0);
        }
        void add(std::string_view bytes){
            if(!hash || bytes.size()>ULONG_MAX ||
               BCryptHashData(hash,reinterpret_cast<PUCHAR>(const_cast<char *>(bytes.data())),
                              static_cast<ULONG>(bytes.size()),0)<0)throw std::runtime_error("Pitch cache digest failed");
        }
        std::string finish(){
            std::array<unsigned char,32> data{};
            if(!hash || BCryptFinishHash(hash,data.data(),32,0)<0)return {};
            return encodePluginState({data.begin(),data.end()});
        }
    };
    std::string checksum(std::string_view record) const {
        Digest d;
        d.add(key_);
        d.add(record);
        return d.finish();
    }
#endif
public:
    PitchCache(const std::filesystem::path &root,const std::filesystem::path &path,int index,
               const std::string &state,const Test &test,bool keys,const Progress &progress) noexcept {
#ifdef _WIN32
        try {
            if(root.empty() || !pluginStateHasParameterSnapshot(state) || test.readings.empty() ||
               state.find("\"native\":\"")==state.npos || state.find("\"native\":\"\"")!=state.npos ||
               state.find("\"pending\":true")!=state.npos)return;
            const auto module=pluginModuleSignature(path);
            if(!module || !module->size)return;
            std::ifstream input(module->binary,std::ios::binary);
            if(!input)return;
            Digest d;
            d.add(keys?"keys-v2:":"route-v1:");
            d.add(std::string(pluginFileKind(path))+":"+std::to_string(index)+":"+std::to_string(sampleRate)+":");
            d.add(pathToUtf8(module->binary));
            d.add(":"+std::to_string(module->size)+":");
            std::array<char,65536> block;
            for(auto left=module->size;left;){
                auto n=static_cast<std::streamsize>(std::min<std::uintmax_t>(left,block.size()));
                if(progress.cancel.load() || !input.read(block.data(),n))return;
                d.add({block.data(),static_cast<std::size_t>(n)});
                left-=n;
            }
            if(pluginModuleSignature(path)!=module)return;
            d.add(std::to_string(state.size())+":");
            d.add(state);
            for(const auto &r:test.readings)d.add({reinterpret_cast<const char *>(&r.targetHz),sizeof(r.targetHz)});
            key_=d.finish();
            if(!key_.empty())file_=root/"pitch-v1"/(key_+".cal");
        }catch(const std::exception &){file_.clear();}
#endif
    }
    std::string read() const noexcept {
#ifdef _WIN32
        try {
            if(file_.empty())return {};
            std::ifstream in(file_,std::ios::binary|std::ios::ate);
            if(!in || in.tellg()<=64 || in.tellg()>16384)return {};
            std::string bytes(static_cast<std::size_t>(in.tellg()),'\0');
            in.seekg(0);
            if(!in.read(bytes.data(),bytes.size()))return {};
            auto record=bytes.substr(64);
            if(checksum(record)==bytes.substr(0,64))return record;
        }catch(const std::exception &){}
#endif
        return {};
    }
    void write(const std::string &record) const noexcept {
#ifdef _WIN32
        try {
            if(file_.empty() || record.empty() || record.size()>16320)return;
            auto sum=checksum(record);
            if(sum.empty())return;
            std::filesystem::create_directories(file_.parent_path());
            auto temp=file_;
            temp+="."+newId()+".tmp";
            std::ofstream out(temp,std::ios::binary);
            if(!out)return;
            out<<sum<<record;
            out.close();
            std::error_code ec;
            if(out)std::filesystem::rename(temp,file_,ec);
            if(!out || ec)std::filesystem::remove(temp,ec);
        }catch(const std::exception &){}
#endif
    }
};
} // namespace cw::pitchTest
