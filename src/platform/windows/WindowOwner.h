// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
namespace cw {
inline constexpr wchar_t pluginModalDepthProperty[]=L"Centweave.PluginModalDepth";
inline constexpr wchar_t pluginModalBlockProperty[]=L"Centweave.PluginModalBlock";
inline constexpr wchar_t pluginModalConcealProperty[]=L"Centweave.PluginModalConceal";
inline constexpr wchar_t pluginModalHiddenProperty[]=L"Centweave.PluginModalHidden";
inline constexpr wchar_t pluginModalServiceProperty[]=L"Centweave.PluginModalService";
inline constexpr UINT pluginModalServiceMessage=WM_APP+0x326;
// GUI-owner thread only; never infer an owner from a foreground window.
inline HWND &applicationWindowSlot() noexcept {static HWND window=nullptr;return window;}
inline void setApplicationWindowOwner(HWND window) noexcept {applicationWindowSlot()=window;}
inline HWND applicationWindowOwner() noexcept {
    const auto window=applicationWindowSlot();
    if(!window || !IsWindow(window))return nullptr;
    DWORD process=0;
    const auto thread=GetWindowThreadProcessId(window,&process);
    return thread==GetCurrentThreadId() && process==GetCurrentProcessId()?window:nullptr;
}
struct ExternalEditorOwner {HWND window=nullptr;DWORD process=0;};
inline ExternalEditorOwner &externalEditorOwnerSlot() noexcept {static ExternalEditorOwner owner;return owner;}
inline bool validExternalEditorOwner(HWND window,DWORD parentProcess) noexcept {
    if(!window)return true;
    DWORD process=0;
    return parentProcess && IsWindow(window) && GetWindowThreadProcessId(window,&process) &&
        process==parentProcess && GetAncestor(window,GA_ROOT)==window;
}
inline bool setExternalEditorWindowOwner(HWND window,DWORD parentProcess) noexcept {
    externalEditorOwnerSlot()={};
    if(!validExternalEditorOwner(window,parentProcess))return false;
    externalEditorOwnerSlot()={window,parentProcess};return true;
}
inline HWND pluginEditorWindowOwner() noexcept {
    if(const auto local=applicationWindowOwner())return local;
    const auto owner=externalEditorOwnerSlot();
    return validExternalEditorOwner(owner.window,owner.process)?owner.window:nullptr;
}
inline bool pluginEditorModalBlocked() noexcept {
    const auto owner=pluginEditorWindowOwner();
    return owner && GetPropW(owner,pluginModalDepthProperty)!=nullptr;
}
}
#endif
