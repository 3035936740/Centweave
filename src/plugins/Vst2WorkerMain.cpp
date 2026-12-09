// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/PluginWorker.h"
#include <fstream>
#include <nlohmann/json.hpp>
#include <string_view>

int wmain(int argc, wchar_t **argv) {
    static_assert(sizeof(void *)==4);
    try {
        if(argc==3 && std::wstring_view(argv[1])==L"--plugin-worker")return cw::runPluginWorker(argv[2]);
        if(argc==4 && std::wstring_view(argv[1])==L"--scan-plugin"){
            std::ofstream report(std::filesystem::path(argv[3]),std::ios::binary);
            try{
                auto plugin=cw::makePlugin(argv[2],48000,0,{});
                report << nlohmann::json{{"ok",true},{"pitchSupport",plugin->pitchSupport()},{"parameters",plugin->parameters().size()}}.dump();
                return report ? 0 : 2;
            }catch(const std::exception &error){
                report << nlohmann::json{{"ok",false},{"error",error.what()}}.dump();
                return 1;
            }
        }
    }catch(const std::exception &){return 1;}
    return 2;
}
