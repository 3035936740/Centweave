// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstdint>
#include <string_view>
namespace cw {
// Match the Windows binary from the Six Sines v1.2.1 release.
inline bool vst3IsSixSines121(const char (&cid)[16],std::string_view name,
                                         std::string_view vendor,std::string_view version) noexcept {
#ifdef _WIN32
    constexpr std::array<std::uint8_t,16> sixSines{0x30,0xd2,0xc6,0x48,0xcc,0xaa,0xba,0x57,
        0x97,0x6d,0x20,0xde,0xff,0x9b,0x93,0xc1};
    constexpr std::array<std::uint8_t,16> sixSinesSevenOuts{0x34,0x6d,0xa6,0x37,0x83,0xe2,0x83,0x56,
        0xb9,0x52,0xcd,0x15,0xe5,0x0b,0xaa,0x6c};
    if(vendor!="BaconPaul" || version!="1.2.0.18ecb36")return false;
    if(name!="Six Sines" && name!="Six Sines, Seven Outs")return false;
    const auto &expected=name=="Six Sines"?sixSines:sixSinesSevenOuts;
    for(unsigned i=0;i<16;++i)if(static_cast<std::uint8_t>(cid[i])!=expected[i])return false;
    return true;
#else
    (void)cid;(void)name;(void)vendor;(void)version;return false;
#endif
}
// Verified Windows build only. Match SDK identity/version, never a filename.
inline bool vst3IsDexed101(const char (&cid)[16],std::string_view name,
                           std::string_view vendor,std::string_view version) noexcept {
#ifdef _WIN32
    constexpr std::array<std::uint8_t,16> dexed{0x01,0xef,0xcd,0xab,0x82,0x91,0xeb,0xfa,0x44,0x47,0x53,0x42,0x44,0x65,0x78,0x64};
    if(name!="Dexed" || vendor!="Digital Suburban" || version!="1.0.1")return false;
    for(unsigned i=0;i<16;++i)if(static_cast<std::uint8_t>(cid[i])!=dexed[i])return false;
    return true;
#else
    (void)cid;(void)name;(void)vendor;(void)version;return false;
#endif
}
// Dexed ignores Program selection for two wall-clock seconds after state
// restore. This margin accounts for its integer-second clock.
inline constexpr unsigned dexed101RestoreSettleMs=2100;
inline unsigned vst3ProgramRestoreSettleMs(const char (&cid)[16],std::string_view name,
                                           std::string_view vendor,std::string_view version) noexcept {
    return vst3IsDexed101(cid,name,vendor,version)?dexed101RestoreSettleMs:0;
}
}
