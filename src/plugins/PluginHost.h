// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <filesystem>
#include <memory>
namespace cw {
std::unique_ptr<IInstrument> makeClap(const std::filesystem::path &, double sampleRate,int index);
std::unique_ptr<IInstrument> makeVst3(const std::filesystem::path &, double sampleRate,int index);
std::unique_ptr<IInstrument> makePlugin(const std::filesystem::path &,double sampleRate,int index,const std::string &state);
std::string capturePluginState(IInstrument &);
void restorePluginState(IInstrument &,const std::string &);
void scanPluginIsolated(const std::filesystem::path &,const std::filesystem::path &cache);
std::string encodePluginState(const std::vector<std::uint8_t> &);
std::vector<std::uint8_t> decodePluginState(const std::string &);
}
