// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/base/keycodes.h>
#ifdef _WIN32
#include "platform/windows/WindowOwner.h"
#endif
namespace cw {
inline bool forwardVst3Key(Steinberg::IPlugView &view,unsigned key,unsigned flags,bool down){
#ifdef _WIN32
    using namespace Steinberg;
    int16 code=0;
    if(key>=VK_F1 && key<=VK_F12)code=int16(KEY_F1+key-VK_F1);
    else if(key>=VK_F13 && key<=VK_F24)code=int16(KEY_F13+key-VK_F13);
    else if(key>=VK_NUMPAD0 && key<=VK_NUMPAD9)code=int16(KEY_NUMPAD0+key-VK_NUMPAD0);
    else if((key>='0' && key<='9') || (key>='A' && key<='Z'))code=CharToVirtualKeyCode(tchar(key));
    else switch(key){
        case VK_BACK:code=KEY_BACK;break;case VK_TAB:code=KEY_TAB;break;
        case VK_CLEAR:code=KEY_CLEAR;break;case VK_RETURN:code=(flags&0x100)?KEY_ENTER:KEY_RETURN;break;
        case VK_PAUSE:code=KEY_PAUSE;break;case VK_ESCAPE:code=KEY_ESCAPE;break;
        case VK_SPACE:code=KEY_SPACE;break;case VK_END:code=KEY_END;break;
        case VK_HOME:code=KEY_HOME;break;case VK_LEFT:code=KEY_LEFT;break;
        case VK_UP:code=KEY_UP;break;case VK_RIGHT:code=KEY_RIGHT;break;case VK_DOWN:code=KEY_DOWN;break;
        case VK_PRIOR:code=KEY_PAGEUP;break;case VK_NEXT:code=KEY_PAGEDOWN;break;
        case VK_SELECT:code=KEY_SELECT;break;case VK_PRINT:code=KEY_PRINT;break;
        case VK_SNAPSHOT:code=KEY_SNAPSHOT;break;case VK_INSERT:code=KEY_INSERT;break;
        case VK_DELETE:code=KEY_DELETE;break;case VK_HELP:code=KEY_HELP;break;
        case VK_MULTIPLY:code=KEY_MULTIPLY;break;case VK_ADD:code=KEY_ADD;break;
        case VK_SEPARATOR:code=KEY_SEPARATOR;break;case VK_SUBTRACT:code=KEY_SUBTRACT;break;
        case VK_DECIMAL:code=KEY_DECIMAL;break;case VK_DIVIDE:code=KEY_DIVIDE;break;
        case VK_NUMLOCK:code=KEY_NUMLOCK;break;case VK_SCROLL:code=KEY_SCROLL;break;
        case VK_SHIFT:case VK_LSHIFT:case VK_RSHIFT:code=KEY_SHIFT;break;
        case VK_CONTROL:case VK_LCONTROL:case VK_RCONTROL:code=KEY_CONTROL;break;
        case VK_MENU:case VK_LMENU:case VK_RMENU:code=KEY_ALT;break;
        case VK_APPS:code=KEY_CONTEXTMENU;break;case VK_LWIN:case VK_RWIN:code=KEY_SUPER;break;
        case VK_MEDIA_PLAY_PAUSE:code=KEY_MEDIA_PLAY;break;case VK_MEDIA_STOP:code=KEY_MEDIA_STOP;break;
        case VK_MEDIA_PREV_TRACK:code=KEY_MEDIA_PREV;break;case VK_MEDIA_NEXT_TRACK:code=KEY_MEDIA_NEXT;break;
        case VK_VOLUME_UP:code=KEY_VOLUME_UP;break;case VK_VOLUME_DOWN:code=KEY_VOLUME_DOWN;break;
    }
    BYTE state[256]{};if(!GetKeyboardState(state))return false;
    int16 modifiers=0;
    if(state[VK_SHIFT]&0x80)modifiers|=kShiftKey;
    if(state[VK_MENU]&0x80)modifiers|=kAlternateKey;
    if(state[VK_CONTROL]&0x80)modifiers|=kCommandKey;
    if((state[VK_LWIN]|state[VK_RWIN])&0x80)modifiers|=kControlKey;
    wchar_t text[4]{};
    // Read-only translation: leave dead-key/IME state to TranslateMessage.
    const auto count=ToUnicodeEx(key,(flags&0xff)|(down?0u:0x8000u),state,text,4,4u|(down?0u:2u),GetKeyboardLayout(0));
    if(count<0 || count>1)return false;
    const auto character=count==1?char16(text[0]):char16(0);
    if(!code && !character)return false;
    const bool handled=(down?view.onKeyDown(character,code,modifiers):view.onKeyUp(character,code,modifiers))==kResultTrue;
    if(handled && count==1){
        // The caller will suppress TranslateMessage for a consumed key. Commit
        // its translation here so a previously pending dead key is not left in
        // the Windows keyboard buffer after delivering the composed character.
        ToUnicodeEx(key,(flags&0xff)|(down?0u:0x8000u),state,text,4,down?0u:2u,GetKeyboardLayout(0));
    }
    return handled;
#else
    (void)view;(void)key;(void)flags;(void)down;return false;
#endif
}
}
