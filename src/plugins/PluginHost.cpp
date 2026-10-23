// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "core/Model.h"
#include "plugins/NativeEditor.h"
#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <cmath>
#include <unordered_set>
namespace cw {
void scanPluginIsolated(const std::filesystem::path &path, const std::filesystem::path &cache) {
    std::filesystem::create_directories(cache);
    auto report = cache / (newId() + ".json");
    wchar_t executable[32768]{};
    GetModuleFileNameW(nullptr, executable, 32768);
    std::wstring command = L"\"" + std::wstring(executable) + L"\" --scan-plugin \"" +
                           path.wstring() + L"\" \"" + report.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process))
        throw std::runtime_error("Cannot start isolated plugin scanner");
    auto wait = WaitForSingleObject(process.hProcess, 15000);
    DWORD code = 1;
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 1000);
    } else
        GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (code || !std::filesystem::exists(report))
        throw std::runtime_error(
            "Plugin scanner failed, timed out or crashed; main application was protected");
    std::ifstream input(report);
    auto result = nlohmann::json::parse(input);
    if (!result.value("ok", false))
        throw std::runtime_error(result.value("error", std::string("Plugin scan failed")));
}
std::string encodePluginState(const std::vector<std::uint8_t> &data) {
    static const char hex[] = "0123456789abcdef";
    std::string text;
    for (auto x : data) {
        text += hex[x >> 4];
        text += hex[x & 15];
    }
    return text;
}
std::vector<std::uint8_t> decodePluginState(const std::string &text) {
    if (text.size() % 2 || text.size() > 128 * 1024 * 1024)
        throw std::runtime_error("Invalid plugin state");
    auto digit = [](char c) {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        throw std::runtime_error("Invalid plugin state hex");
    };
    std::vector<std::uint8_t> data;
    data.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2)
        data.push_back(digit(text[i]) * 16 + digit(text[i + 1]));
    return data;
}
// Non-processing thread only: native save flushes pending controller updates.
std::string capturePluginState(IInstrument &plugin) {
    const auto state=plugin.saveState();
    if(state.size()>64*1024*1024)throw std::runtime_error("Plugin native state too large");
    const auto parameters=plugin.parameters();
    if(parameters.size()>512)throw std::runtime_error("Plugin parameter snapshot too large");
    std::unordered_set<std::uint32_t> ids;
    nlohmann::json saved={{"version",1},{"native",encodePluginState(state)},{"parameters",nlohmann::json::array()}};
    for(const auto &parameter:parameters) {
        if(!std::isfinite(parameter.value) || parameter.value<0 || parameter.value>1 || !ids.insert(parameter.id).second)throw std::runtime_error("Invalid plugin parameter snapshot");
        saved["parameters"].push_back({{"id",parameter.id},{"value",parameter.value}});
    }
    auto text="cwv-plugin-state:"+saved.dump();
    if(text.size()>128*1024*1024)throw std::runtime_error("Plugin snapshot too large");
    return text;
}
void restorePluginState(IInstrument &plugin,const std::string &state) {
    constexpr std::string_view prefix="cwv-plugin-state:";
    if(!state.starts_with(prefix)){plugin.loadState(decodePluginState(state));return;}
    if(state.size()>128*1024*1024)throw std::runtime_error("Plugin snapshot too large");
    const auto saved=nlohmann::json::parse(state.substr(prefix.size()));
    if(!saved.at("version").is_number_integer() || saved.at("version")!=1 || !saved.at("parameters").is_array() || saved.at("parameters").size()>512)throw std::runtime_error("Unsupported plugin snapshot");
    std::vector<PluginParameter> values;std::unordered_set<std::uint32_t> ids;
    for(const auto &entry:saved.at("parameters")) {
        if(!entry.at("id").is_number_integer())throw std::runtime_error("Invalid plugin snapshot parameter ID");
        const auto raw=entry.at("id").get<std::uint64_t>();const auto value=entry.at("value").get<double>();
        if(raw>UINT32_MAX || !std::isfinite(value) || value<0 || value>1 || !ids.insert(std::uint32_t(raw)).second)throw std::runtime_error("Invalid plugin snapshot parameter");
        values.push_back({std::uint32_t(raw),{},value});
    }
    plugin.loadState(decodePluginState(saved.at("native").get<std::string>()));
    const auto restored=plugin.parameters();bool applied=false;
    for(const auto &parameter:values) {
        const auto found=std::find_if(restored.begin(),restored.end(),[&](const auto &p){return p.id==parameter.id;});
        if(found==restored.end() || !std::isfinite(found->value) || found->value<0 || found->value>1)throw std::runtime_error("Saved plugin parameter unavailable");
        if(std::abs(found->value-parameter.value)>1e-5){plugin.setParameter(parameter.id,parameter.value);applied=true;}
    }
    if(applied) {
        plugin.saveState(); // Flush queued parameter edits; never runs on the audio callback.
        const auto current=plugin.parameters();
        for(const auto &parameter:values) {
            const auto found=std::find_if(current.begin(),current.end(),[&](const auto &p){return p.id==parameter.id;});
            if(found==current.end() || !std::isfinite(found->value) || std::abs(found->value-parameter.value)>1e-5)throw std::runtime_error("Plugin parameter snapshot restore failed");
        }
    }
}
std::unique_ptr<IInstrument> makePlugin(const std::filesystem::path &path, double sr, int index,
                                        const std::string &state) {
    auto ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    auto instrument = ext == ".clap" ? makeClap(path, sr, index) : makeVst3(path, sr, index);
    if (!state.empty())
        restorePluginState(*instrument,state);
    return instrument;
}
} // namespace cw
