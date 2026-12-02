// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "platform/windows/WindowOwner.h"
#ifdef _WIN32
#include <imm.h>
namespace cw {
// No editor pointers: callable from plugin-owned GUI threads.
struct PluginModalInputFilter {
    static bool textInput(const MSG &message) noexcept {
        switch (message.message) {
        case WM_CHAR: case WM_SYSCHAR: case WM_IME_CHAR:
        case WM_DEADCHAR: case WM_SYSDEADCHAR: case WM_IME_STARTCOMPOSITION:
            return true;
        case WM_UNICHAR:
            return message.wParam != UNICODE_NOCHAR;
        case WM_IME_COMPOSITION:
            // Block preedit, navigation within composition, and commits.
            // Keep cancellation and WM_IME_ENDCOMPOSITION for cleanup.
            return (message.lParam & (GCS_COMPREADSTR | GCS_COMPREADATTR |
                    GCS_COMPREADCLAUSE | GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE |
                    GCS_CURSORPOS | GCS_DELTASTART | GCS_RESULTREADSTR |
                    GCS_RESULTREADCLAUSE | GCS_RESULTSTR | GCS_RESULTCLAUSE | CS_INSERTCHAR)) != 0;
        default:
            return false;
        }
    }
    static bool pointerInput(UINT message) noexcept {
        switch(message) {
        case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP:
        case WM_NCPOINTERDOWN: case WM_NCPOINTERUPDATE: case WM_NCPOINTERUP:
        case WM_POINTERWHEEL: case WM_POINTERHWHEEL:
            return true;
        default:
            // Keep capture-change and leave notifications for gesture cleanup.
            return (message>=WM_MOUSEFIRST && message<=WM_MOUSELAST) ||
                   (message>=WM_NCMOUSEMOVE && message<=WM_NCXBUTTONDBLCLK);
        }
    }
    static bool blocked(HWND window) noexcept {
        // Foreign GUI threads must never dereference the editor object.
        // HWND ownership and modal properties provide the required boundary.
        bool editor=false;
        auto root=window?GetAncestor(window,GA_ROOT):nullptr;
        for(unsigned depth=0;root && depth<64;++depth,root=GetWindow(root,GW_OWNER)){
            wchar_t name[64]{};GetClassNameW(root,name,64);
            if(!lstrcmpW(name,L"CentweavePluginEditor")){
                editor=true;if(!IsWindowEnabled(root))return true;
            }
            if(editor && GetPropW(root,pluginModalDepthProperty))return true;
        }
        return false;
    }
    static LRESULT CALLBACK activation(int code,WPARAM window,LPARAM data){
        if((code==HCBT_ACTIVATE || code==HCBT_SETFOCUS) &&
           blocked(reinterpret_cast<HWND>(window)))return 1;
        return CallNextHookEx(nullptr,code,window,data);
    }
    static LRESULT CALLBACK messages(int code,WPARAM removed,LPARAM data){
        if(code==HC_ACTION && removed==PM_REMOVE && data){
            auto &m=*reinterpret_cast<MSG*>(data);
            const bool key=m.message==WM_KEYDOWN || m.message==WM_KEYUP ||
                           m.message==WM_SYSKEYDOWN || m.message==WM_SYSKEYUP;
            if((key || pointerInput(m.message) || textInput(m)) && blocked(m.hwnd)){
                m.message=WM_NULL;m.wParam=0;m.lParam=0;
            }
        }
        return CallNextHookEx(nullptr,code,removed,data);
    }
};
} // namespace cw
#endif
