// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <nlohmann/json_fwd.hpp>
namespace cw {
inline constexpr int intervalMappingVersion=101,rankMappingVersion=102,notationVersion=103,subgroupVersion=104;
void saveFjs(nlohmann::json &,const Pattern &);
void readFjs(const nlohmann::json &,Pattern &,int version);
void saveIntervalMappings(nlohmann::json &,const Document &);
void saveMarkerMapping(nlohmann::json &,const MarkerMapping &);
void saveNominalLink(nlohmann::json &,const NominalLink &);
void readIntervalMappings(const nlohmann::json &,Document &,int version);
void readMarkerMapping(const nlohmann::json &,Marker &,int version);
void readNominalLink(const nlohmann::json &,PitchLink &,int version);
}
