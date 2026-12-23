// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <string_view>

namespace cw::examples {
inline constexpr auto demo="example.cwv";
inline constexpr auto bach="Bach-BWV846-JI.cwv";
inline constexpr auto liszt="Liszt-S140-4b-JI.cwv";
inline constexpr auto bumblebee="Flight-of-the-Bumblebee-22EDO-zhenlige.cwv";
inline constexpr auto audio="Audio-Clips.cwv";
inline constexpr auto links="Pitch-Links.cwv";
inline constexpr auto testament="False-Testament.cwv";
inline constexpr auto overclocked="Overclocked-Reason.cwv";
// False Testament starts with one 2/4 bar, then 4/4. Repeat bars [10, 66).
inline constexpr int testamentLoopStart=34, testamentLoopEnd=258;
inline constexpr auto practiceMidi="False-Testament.mid";
inline constexpr std::array<std::string_view,8> songs{demo,testament,overclocked,bach,liszt,bumblebee,audio,links};
// Lessons follow a file even when the menu order changes.
consteval int indexOf(std::string_view file) {
    for(int i=0;i<int(songs.size());++i)if(songs[i]==file)return i;
    throw "Example project is missing from the menu";
}
inline constexpr auto practiceWave="resources/samples/Melodic/Guitar_Db_Minor_74BPM.wav";
inline constexpr auto chainId="pythagorean-fifths";
inline constexpr auto practiceId="fifths-practice";
}
