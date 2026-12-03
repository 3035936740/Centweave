// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Paths.h"
#include "platform/Process.h"
#include <CoreFoundation/CoreFoundation.h>
#include <stdexcept>
#include <utility>

namespace cw {
inline CFBundleRef createPluginBundle(const std::filesystem::path &path) {
    const auto absolute=std::filesystem::canonical(path);
    const auto &native=absolute.native();
    auto url=CFURLCreateFromFileSystemRepresentation(kCFAllocatorDefault,
        reinterpret_cast<const UInt8 *>(native.data()),CFIndex(native.size()),true);
    if(!url)return nullptr;
    const auto bundle=CFBundleCreate(kCFAllocatorDefault,url);
    CFRelease(url);
    return bundle;
}

inline std::filesystem::path macPluginExecutable(const std::filesystem::path &path) {
    if(!std::filesystem::is_directory(path))return path;
    const auto bundle=createPluginBundle(path);
    if(!bundle)throw std::runtime_error("Cannot read macOS plugin bundle");
    const auto url=CFBundleCopyExecutableURL(bundle);
    CFRelease(bundle);
    if(!url)throw std::runtime_error("macOS plugin bundle executable missing");
    // The filesystem representation API takes a byte buffer and preserves paths with non-ASCII names.
    struct Url {
        CFURLRef ref;
        ~Url(){CFRelease(ref);}
    } executable{url};
    std::vector<UInt8> bytes(1024);
    while(!CFURLGetFileSystemRepresentation(executable.ref,true,bytes.data(),CFIndex(bytes.size()))){
        if(bytes.size()>=65536)throw std::runtime_error("Cannot read macOS plugin executable path");
        bytes.resize(bytes.size()*2);
    }
    return pathFromUtf8(reinterpret_cast<const char *>(bytes.data()));
}

class MacPluginModule {
    SharedLibrary file_;
    CFBundleRef bundle_ = nullptr;
public:
    MacPluginModule()=default;
    explicit MacPluginModule(const std::filesystem::path &path) {
        if(!std::filesystem::is_directory(path)){file_=SharedLibrary(path);return;}
        bundle_=createPluginBundle(path);
        if(bundle_ && !CFBundleLoadExecutable(bundle_))reset();
    }
    ~MacPluginModule(){reset();}
    MacPluginModule(MacPluginModule &&other) noexcept
        : file_(std::move(other.file_)),bundle_(std::exchange(other.bundle_,nullptr)) {}
    MacPluginModule &operator=(MacPluginModule &&other) noexcept {
        if(this!=&other){
            reset();
            file_=std::move(other.file_);
            bundle_=std::exchange(other.bundle_,nullptr);
        }
        return *this;
    }
    void reset() noexcept {
        // Another host instance can retain this bundle. Leave executable
        // lifetime with Core Foundation instead of forcibly unloading it.
        if(bundle_)CFRelease(std::exchange(bundle_,nullptr));
        file_.reset();
    }
    bool loaded() const noexcept {return bundle_ || file_.loaded();}
    CFBundleRef bundle() const noexcept {return bundle_;}
    void *handle() const noexcept {return bundle_?static_cast<void *>(bundle_):file_.handle();}
    void *symbol(const char *name) const {
        return lookup(name,false);
    }
    void *dataSymbol(const char *name) const {
        return lookup(name,true);
    }
private:
    void *lookup(const char *name,bool data) const {
        if(!bundle_)return file_.symbol(name);
        const auto symbolName=CFStringCreateWithCString(kCFAllocatorDefault,name,kCFStringEncodingASCII);
        if(!symbolName)return nullptr;
        const auto symbol=data?CFBundleGetDataPointerForName(bundle_,symbolName):
                               CFBundleGetFunctionPointerForName(bundle_,symbolName);
        CFRelease(symbolName);
        return symbol;
    }
};
} // namespace cw
