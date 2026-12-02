// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/IInstrument.h"
#include <filesystem>
#include <memory>
namespace cw {
bool isBuiltinInstrument(const Channel &) noexcept;
bool sameInstrumentSource(const Channel &,const Channel &) noexcept;
std::unique_ptr<IInstrument> makeBuiltinInstrument(const Channel &,const std::filesystem::path &root,double rate,bool offline=false,const std::filesystem::path &overrideFile={},const Document *timeline=nullptr);
}
