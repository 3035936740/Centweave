// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <atomic>
#include <filesystem>
#include <variant>
namespace cw {
enum class ResourceTarget { Instrument, Effect, CompTake, SpectralMask, DrumSample };
enum class ResourceStatus { Found, Missing, Unavailable };
struct ProjectResource {
    ResourceTarget target=ResourceTarget::Instrument;
    std::string ownerId,name,kind,reference;
    std::filesystem::path resolved;
    ResourceStatus status=ResourceStatus::Missing;
    std::string error;
};
std::vector<ProjectResource> projectResourceReferences(const Document &,const std::filesystem::path &base);
std::vector<ProjectResource> auditProjectResources(std::vector<ProjectResource>,const std::atomic<bool> *cancel=nullptr);
struct ResourceSearchResult {std::vector<std::filesystem::path> candidates;std::size_t visited=0,skipped=0;bool truncated=false;};
ResourceSearchResult findResourceCandidates(const ProjectResource &,const std::filesystem::path &folder,
                                            const std::atomic<bool> *cancel=nullptr,std::size_t maxEntries=10000);
struct ResourceRelinkPlan {
    ProjectResource resource;
    std::variant<Channel,PluginSlot,CompTake,SpectralMaskEdit> expected;
    std::filesystem::path replacement;
};
ResourceRelinkPlan planResourceRelink(const Document &,const ProjectResource &,const std::filesystem::path &);
// Worker thread. Plugins always use the existing isolated runtime host, even if playback isolation is off.
void validateResourceRelink(const ResourceRelinkPlan &,const std::filesystem::path &workerExecutable={},const std::atomic<bool> *cancel=nullptr);
// GUI command after validation. Checks stable ownership and rejects stale plans atomically; changes paths only.
void applyResourceRelinks(Document &,const std::vector<ResourceRelinkPlan> &);
}
