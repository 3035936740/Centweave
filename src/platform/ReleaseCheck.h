// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <string_view>

namespace cw {
inline constexpr char centweaveRepository[] = "https://github.com/3035936740/Centweave";
inline constexpr char centweaveReleases[] = "https://github.com/3035936740/Centweave/releases";
inline constexpr char centweaveLicense[] = "https://github.com/3035936740/Centweave/blob/main/LICENSE";

struct ReleaseCheck {
    enum class Status { Failed, NoRelease, UnknownVersion, Current, Available };
    Status status = Status::Failed;
    std::string version;
};

ReleaseCheck compareReleaseVersions(std::string_view releasesJson, std::string_view installed);
ReleaseCheck checkReleaseUpdate(std::string_view installed);
}
