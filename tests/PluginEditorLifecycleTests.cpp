// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/DirectPluginReceiver.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/NativeEditor.h"
#include "platform/Process.h"
#include "core/Paths.h"
#include "platform/windows/WindowOwner.h"
#include "platform/windows/ModalWindows.h"
#include "platform/FileDialogs.h"
#include "project/ProjectIO.h"
#include <nlohmann/json.hpp>
#include <commctrl.h>
#include <objbase.h>
#include <shobjidl.h>
#include <chrono>
#include <thread>
#include <fstream>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <wincodec.h>
#include <wrl/client.h>
#include <iostream>
#include <vector>
#include <cstring>
#include <pluginterfaces/base/keycodes.h>
static void check(bool value,const char *why){if(!value)throw std::runtime_error(why);}
static unsigned visibleParents(){
    unsigned count=0;
    EnumThreadWindows(GetCurrentThreadId(),[](HWND window,LPARAM data)->BOOL{
        wchar_t type[128]{};GetClassNameW(window,type,128);
        if(!std::wcscmp(type,L"CentweavePluginEditor") && IsWindowVisible(window))++*reinterpret_cast<unsigned*>(data);
        return TRUE;
    },reinterpret_cast<LPARAM>(&count));return count;
}
static std::vector<HWND> ownedEditors(HWND owner,bool visible){
    struct Query{HWND owner;bool visible;std::vector<HWND> windows;}query{owner,visible,{}};
    EnumWindows([](HWND window,LPARAM data)->BOOL{auto &q=*reinterpret_cast<Query *>(data);if(GetWindow(window,GW_OWNER)!=q.owner || (q.visible && !IsWindowVisible(window)))return TRUE;wchar_t name[128]{};GetClassNameW(window,name,128);if(!std::wcscmp(name,L"CentweavePluginEditor"))q.windows.push_back(window);return TRUE;},reinterpret_cast<LPARAM>(&query));
    return query.windows;
}
static bool captureEditor(HWND window,const std::filesystem::path &path){
    RECT client{};check(GetClientRect(window,&client) && client.right>0 && client.bottom>0,"Cannot capture editor client bounds");
    const auto count=std::size_t(client.right)*client.bottom;check(count<=16*1024*1024,"Editor capture exceeds 64 MiB budget");
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=client.right;info.bmiHeader.biHeight=-client.bottom;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void *pixels=nullptr;const auto bitmap=CreateDIBSection(nullptr,&info,DIB_RGB_COLORS,&pixels,nullptr,0);check(bitmap && pixels,"Cannot allocate editor screenshot");
    struct Bitmap{HBITMAP value;~Bitmap(){DeleteObject(value);}}bitmapScope{bitmap};const auto dc=CreateCompatibleDC(nullptr);check(dc,"Cannot allocate screenshot DC");
    struct Dc{HDC value;HGDIOBJ previous;~Dc(){SelectObject(value,previous);DeleteDC(value);}}dcScope{dc,SelectObject(dc,bitmap)};
    check(PrintWindow(window,dc,PW_CLIENTONLY|2),"Native editor does not support client screenshot readback");GdiFlush();
    auto *rgba=static_cast<std::uint32_t *>(pixels);std::size_t changed=0;const auto first=rgba[0]&0xffffff;for(std::size_t i=0;i<count;++i){changed+=(rgba[i]&0xffffff)!=first;rgba[i]|=0xff000000u;}
    using Microsoft::WRL::ComPtr;ComPtr<IWICImagingFactory> factory;check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))),"Cannot create WIC screenshot encoder");
    ComPtr<IWICStream> stream;check(SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE)),"Cannot create screenshot output");
    ComPtr<IWICBitmapEncoder> encoder;check(SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder)) && SUCCEEDED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)),"Cannot initialize screenshot encoder");
    ComPtr<IWICBitmapFrameEncode> frame;check(SUCCEEDED(encoder->CreateNewFrame(&frame,nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(UINT(client.right),UINT(client.bottom))),"Cannot initialize screenshot frame");
    WICPixelFormatGUID format=GUID_WICPixelFormat32bppBGRA;check(SUCCEEDED(frame->SetPixelFormat(&format)) && IsEqualGUID(format,GUID_WICPixelFormat32bppBGRA),"Unexpected screenshot pixel format");
    check(SUCCEEDED(frame->WritePixels(UINT(client.bottom),UINT(client.right)*4,UINT(count*4),static_cast<BYTE *>(pixels))) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()),"Cannot write complete screenshot");
    return changed>count/1000; // Preserve the failed image as diagnostic evidence.
}
struct EditorDisplay {
    HMONITOR monitor=nullptr;
    RECT work{};
    std::wstring name;
    UINT dpi=0;
};
static std::array<EditorDisplay,2> mixedEditorDisplays(){
    std::vector<EditorDisplay> displays;
    check(EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR monitor,HDC,LPRECT,LPARAM context)->BOOL{
        MONITORINFOEXW info{};
        info.cbSize=sizeof(info);
        if(!GetMonitorInfoW(monitor,reinterpret_cast<MONITORINFO *>(&info)))return FALSE;
        // A hidden Per-Monitor V2 window takes its DPI from this real screen.
        // Querying the existing plugin before it moves only sees its old DPI.
        const auto probe=CreateWindowExW(0,L"STATIC",nullptr,WS_POPUP,info.rcWork.left+8,
            info.rcWork.top+8,16,16,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!probe)return FALSE;
        const auto dpi=GetDpiForWindow(probe);
        DestroyWindow(probe);
        if(!dpi)return FALSE;
        reinterpret_cast<std::vector<EditorDisplay> *>(context)->push_back({monitor,info.rcWork,info.szDevice,dpi});
        return TRUE;
    },reinterpret_cast<LPARAM>(&displays)),"Cannot enumerate physical editor DPI targets");
    check(!displays.empty(),"No active displays for editor acceptance");
    const auto home=std::ranges::find(displays,96u,&EditorDisplay::dpi);
    if(home!=displays.end())std::iter_swap(displays.begin(),home);
    const auto other=std::find_if(displays.begin()+1,displays.end(),[&](const auto &display){
        return display.dpi!=displays.front().dpi;
    });
    check(other!=displays.end(),"Mixed-DPI acceptance needs two active displays with different effective DPI");
    return {displays.front(),*other};
}
static POINT editorScreenPoint(HWND window,POINT client){
    auto screen=client;
    check(ClientToScreen(window,&screen),"Cannot find physical editor client point");
    auto recovered=screen;
    check(ScreenToClient(window,&recovered) && recovered.x==client.x && recovered.y==client.y,
          "Physical pointer position did not roundtrip through the editor");
    return screen;
}
// The known Magical8bitPlug2 skin is 640 px wide at its 96-DPI reference size.
static constexpr LONG magicalSkinReferenceWidth=640;
static constexpr POINT magicalSkinAdvancedReferencePoint{495,26};
static POINT magicalSkinAdvancedPoint(LONG clientWidth) noexcept{
    const auto scale=double(clientWidth)/magicalSkinReferenceWidth;
    return {LONG(std::lround(magicalSkinAdvancedReferencePoint.x*scale)),
            LONG(std::lround(magicalSkinAdvancedReferencePoint.y*scale))};
}
static void clickOwnedEditor(HWND window,POINT client){
    const auto screen=editorScreenPoint(window,client);
    check(GetAncestor(WindowFromPoint(screen),GA_ROOT)==window,"Plugin control is not visible at its physical input position");
    auto target=window;
    for(unsigned depth=0;depth<16;++depth){
        auto point=screen;
        check(ScreenToClient(target,&point),"Cannot map the physical plugin control");
        const auto child=ChildWindowFromPointEx(target,point,CWP_SKIPINVISIBLE|CWP_SKIPDISABLED|CWP_SKIPTRANSPARENT);
        if(!child || child==target)break;
        target=child;
    }
    auto point=screen;
    check(ScreenToClient(target,&point),"Cannot map final physical control position");
    const auto location=MAKELPARAM(point.x,point.y);
    check(PostMessageW(target,WM_MOUSEMOVE,0,location) &&
          PostMessageW(target,WM_LBUTTONDOWN,MK_LBUTTON,location) &&
          PostMessageW(target,WM_LBUTTONUP,0,location),"Cannot deliver physical coordinates to the test-owned plugin");
}
enum class RealEditorProbe { Lifecycle, MixedDpi, SdkDpi };
static int realEditors(const std::filesystem::path &path,const std::filesystem::path &worker,
                       const std::filesystem::path &output,RealEditorProbe mode){
    const bool mixedDpi=mode==RealEditorProbe::MixedDpi,sdkDpi=mode==RealEditorProbe::SdkDpi;
    using json=nlohmann::json;json report={{"plugin",cw::pathToUtf8(path)},{"scope","Real SDK windows and Win32 DPI awareness; parameter edits through host API and device-free paced processing"},{"cases",json::array()},{"passed",false}};
    std::filesystem::create_directories(output);
    auto publish=[&]{std::ofstream stream(output/"report.json");check(bool(stream),"Cannot write real-editor report");stream<<report.dump(2)<<'\n';};
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);check(SUCCEEDED(com),"Real editor COM initialization failed");struct Com{~Com(){CoUninitialize();}}comScope;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto foreground=GetForegroundWindow();
    struct RestoreForeground {
        HWND window;
        bool enabled;
        ~RestoreForeground(){if(enabled && window && IsWindow(window))SetForegroundWindow(window);}
    } restoreForeground{foreground,mixedDpi};
    if(mixedDpi)report["scope"]="Real editor across distinct physical DPI; no DPI messages injected";
    if(sdkDpi)report["scope"]="SDK geometry after WM_DPICHANGED on one desktop";
    const auto owner=CreateWindowExW(0,L"STATIC",L"Centweave editor acceptance owner",WS_OVERLAPPEDWINDOW,100,100,800,600,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);check(owner,"Cannot create acceptance owner");
    struct Owner{HWND window;~Owner(){cw::setApplicationWindowOwner(nullptr);DestroyWindow(window);}}ownerScope{owner};cw::setApplicationWindowOwner(owner);
    std::uint64_t guiEditValues=0;
    auto pump=[&](cw::IInstrument *instrument,unsigned milliseconds){const auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(milliseconds);do{MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}if(instrument)instrument->mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}while(std::chrono::steady_clock::now()<until);
        // No continuous device callback in this harness: a control snapshot
        // polls remote UI notifications, then consume edits as AppShell does.
        if(instrument){(void)instrument->parameters();cw::PluginEditEvent event;unsigned count=0;while(count<1024 && instrument->popPluginEdit(event)){if(event.kind==cw::PluginEditKind::Value)++guiEditValues;++count;}check(count<1024 && !instrument->takePluginEditOverflow(),"Real editor edit-feedback overflow");}
    };
    auto readback=[&](cw::IInstrument *instrument,HWND window,const std::filesystem::path &file){for(unsigned attempt=0;attempt<10;++attempt){if(captureEditor(window,file))return attempt+1;RedrawWindow(window,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW);pump(instrument,100);}throw std::runtime_error("Editor screenshot has no meaningful rendered content after bounded paint wait");};
    try{
    const auto displays=mixedDpi?mixedEditorDisplays():std::array<EditorDisplay,2>{};
    for(bool isolated:{false,true}){
        guiEditValues=0;json result={{"isolated",isolated},{"passed",false}};
        auto create=[&](const std::string &state){auto source=isolated?cw::makeRemotePlugin(worker,path,48000,0,state):cw::makePlugin(path,48000,0,state);return source;};
        auto instrument=create({});check(instrument->showEditor(),"Real SDK editor refused opening");pump(instrument.get(),150);
        auto windows=ownedEditors(owner,true);check(windows.size()==1,"Real editor is not visible exactly once under its explicit owner");RECT client{};check(GetClientRect(windows[0],&client) && client.right>0 && client.bottom>0,"Real editor client dimensions invalid");result["clientWidth"]=client.right;result["clientHeight"]=client.bottom;result["dpi"]=GetDpiForWindow(windows[0]);
        result["perMonitorDpiV2"]=AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(windows[0]),
            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)!=FALSE;
        check(result["perMonitorDpiV2"].get<bool>(),isolated?"Isolated plugin editor is not per-monitor DPI aware v2":"Direct plugin editor is not per-monitor DPI aware v2");
        if(sdkDpi){
            const auto editor=windows.front();
            result["sdkDpiSteps"]=json::array();
            report["cases"].push_back(std::move(result));
            auto &sdkResult=report["cases"].back();
            SIZE baseline{};
            for(const unsigned dpi:{96u,120u,96u,144u,120u,96u}){
                RECT outer{};
                check(GetWindowRect(editor,&outer),"Cannot measure the test editor geometry");
                SendMessageW(editor,WM_DPICHANGED,MAKELONG(dpi,dpi),reinterpret_cast<LPARAM>(&outer));
                check(GetClientRect(editor,&client) && client.right>0 && client.bottom>0,
                      "SDK DPI notification lost the editor immediately");
                auto step=json{{"requestedDpi",dpi},{"nativeDpi",GetDpiForWindow(editor)},
                               {"immediateWidth",client.right},{"immediateHeight",client.bottom}};
                pump(instrument.get(),300);
                check(ownedEditors(owner,true)==std::vector<HWND>{editor} && GetClientRect(editor,&client),
                      "SDK DPI notification lost the editor after updates");
                step["width"]=client.right;
                step["height"]=client.bottom;
                sdkResult["sdkDpiSteps"].push_back(std::move(step));
                if(!baseline.cx)baseline={client.right,client.bottom};
            }
            sdkResult["restoredClientSize"]=client.right==baseline.cx && client.bottom==baseline.cy;
            instrument->hideEditor();
            instrument.reset();
            pump(nullptr,30);
            check(ownedEditors(owner,false).empty(),"SDK DPI probe leaked an editor window");
            sdkResult["passed"]=true;
            publish();
            continue;
        }
        if(mixedDpi){
            const auto editor=windows[0];
            result["physicalMoves"]=json::array();
            result["editorHwnd"]=reinterpret_cast<std::uintptr_t>(editor);
            report["cases"].push_back(std::move(result));
            auto &mixedResult=report["cases"].back();
            const auto editorThread=GetWindowThreadProcessId(editor,nullptr);
            auto recordFocus=[&](json &state,const char *key){
                GUITHREADINFO focus{};
                focus.cbSize=sizeof(focus);
                const bool available=editorThread && GetGUIThreadInfo(editorThread,&focus);
                const auto foregroundWindow=GetForegroundWindow();
                DWORD foregroundProcess=0;
                if(foregroundWindow)GetWindowThreadProcessId(foregroundWindow,&foregroundProcess);
                const auto focusRoot=focus.hwndFocus?GetAncestor(focus.hwndFocus,GA_ROOT):nullptr;
                state[key]={{"threadInfoAvailable",available},
                    {"foregroundHwnd",reinterpret_cast<std::uintptr_t>(foregroundWindow)},
                    {"foregroundProcess",foregroundProcess},
                    {"activeHwnd",reinterpret_cast<std::uintptr_t>(focus.hwndActive)},
                    {"focusedHwnd",reinterpret_cast<std::uintptr_t>(focus.hwndFocus)},
                    {"focusRootHwnd",reinterpret_cast<std::uintptr_t>(focusRoot)}};
                return available && foregroundWindow==editor && focus.hwndActive==editor && focusRoot==editor;
            };
            const bool checkSkin=path.filename()==L"Magical8bitPlug2.vst3";
            std::optional<cw::PluginParameter> skin;
            if(checkSkin){
                auto parameters=instrument->parameters();
                const auto advanced=std::find_if(parameters.begin(),parameters.end(),
                    [](const auto &parameter){return parameter.name=="Advanced";});
                check(advanced!=parameters.end(),"Skin coordinates require the installed Advanced control");
                skin=*advanced;
                mixedResult["skinCoordinateReference"]={{"referenceDpi",96},
                    {"clientWidth",magicalSkinReferenceWidth},{"advancedX",magicalSkinAdvancedReferencePoint.x},
                    {"advancedY",magicalSkinAdvancedReferencePoint.y}};
            }
            const auto position=[&](const EditorDisplay &display){
                return SetWindowPos(editor,nullptr,display.work.left+32,display.work.top+40,
                                    0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE;
            };
            // Opening and placing the window on the starting monitor is setup.
            // Do not mix its activation transitions with the screen crossings.
            check(position(displays.front()),"Cannot place editor on the starting screen");
            pump(instrument.get(),150);
            check(MonitorFromWindow(editor,MONITOR_DEFAULTTONULL)==displays.front().monitor &&
                  GetDpiForWindow(editor)==displays.front().dpi,"Starting screen did not settle");
            SetForegroundWindow(editor);
            unsigned stable=0;
            const auto focusDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(stable<3 && std::chrono::steady_clock::now()<focusDeadline){
                pump(instrument.get(),40);
                if(recordFocus(mixedResult,"startupFocus"))++stable;
                else stable=0;
            }
            check(stable==3,"Plugin editor could not establish stable foreground focus");
            SIZE homeSize{};
            for(unsigned step=0;step<3;++step){
                const auto &destination=displays[step%displays.size()];
                auto &state=mixedResult["physicalMoves"].emplace_back(json{
                    {"monitor",cw::pathToUtf8(std::filesystem::path(destination.name))},
                    {"expectedDpi",destination.dpi},{"crossesMonitor",step!=0}});
                check(recordFocus(state,"focusBeforeMove"),"Plugin editor did not have focus before the physical move");
                if(step)check(position(destination),"Cannot move editor to physical screen");
                bool retainedFocus=true;
                for(unsigned sample=0;step && sample<8;++sample){
                    pump(instrument.get(),20);
                    if(!recordFocus(state,"focusAfterMove")){
                        retainedFocus=false;
                        break;
                    }
                }
                if(retainedFocus)retainedFocus=recordFocus(state,"focusAfterMove");
                const auto dpi=GetDpiForWindow(editor);
                state["dpi"]=dpi;
                check(MonitorFromWindow(editor,MONITOR_DEFAULTTONULL)==destination.monitor &&
                      dpi==destination.dpi,"Windows did not deliver the destination DPI to the editor");
                check(ownedEditors(owner,true)==std::vector<HWND>{editor} &&
                      GetClientRect(editor,&client) && client.right>0 && client.bottom>0,
                      "Crossing the monitor boundary lost the native editor or its viewport");
                state["windowFocus"]=retainedFocus;
                state["width"]=client.right;
                state["height"]=client.bottom;
                check(retainedFocus,"Physical DPI crossing left focus outside the plugin");
                if(!step)homeSize={client.right,client.bottom};
                if(step==2 && path.filename()==L"Six Sines.clap"){
                    const bool restored=std::abs(client.right-homeSize.cx)<=1 && std::abs(client.bottom-homeSize.cy)<=1;
                    state["restoredHomeClientSize"]=restored;
                    check(restored,"Six Sines did not restore its original client size after the monitor round trip");
                }
                const auto screen=editorScreenPoint(editor,{client.right/2,client.bottom/2});
                check(GetAncestor(WindowFromPoint(screen),GA_ROOT)==editor,"Editor does not receive pointer hits at its physical viewport");
                const auto file=std::string(isolated?"isolated":"native")+"-monitor-"+std::to_string(step)+".png";
                state["pointerScreenX"]=screen.x;
                state["pointerScreenY"]=screen.y;
                state["paintAttempts"]=readback(instrument.get(),editor,output/file);
                if(skin && step){
                    // Use the SDK viewport width. It may keep the skin's
                    // reference size on a display with a different desktop DPI.
                    const auto point=magicalSkinAdvancedPoint(client.right);
                    check(point.x>=0 && point.y>=0 && point.x<client.right && point.y<client.bottom,
                          "Advanced control falls outside the negotiated skin viewport");
                    state["skinInput"]={{"coordinateScale",double(client.right)/magicalSkinReferenceWidth},
                        {"clientX",point.x},{"clientY",point.y}};
                    const auto feedbackBefore=guiEditValues;
                    clickOwnedEditor(editor,point);
                    pump(instrument.get(),240);
                    const auto parameters=instrument->parameters();
                    const auto value=std::ranges::find(parameters,skin->id,&cw::PluginParameter::id);
                    check(value!=parameters.end() && std::abs(value->value-skin->value)>1e-5 &&
                          guiEditValues>feedbackBefore,"Cross-screen plugin skin input did not reach its Advanced control");
                    state["skinValue"]=value->value;
                    skin=*value;
                    RECT afterInput{};
                    check(GetClientRect(editor,&afterInput) && afterInput.right>0 && afterInput.bottom>0,
                          "Plugin SDK input lost its viewport after DPI change");
                    state["widthAfterInput"]=afterInput.right;
                    state["heightAfterInput"]=afterInput.bottom;
                }
            }
            instrument->hideEditor();
            instrument.reset();
            pump(nullptr,30);
            check(ownedEditors(owner,false).empty(),"Physical DPI probe leaked an editor window");
            mixedResult["passed"]=true;
            publish();
            continue;
        }
        result["openReadbackAttempts"]=readback(instrument.get(),windows[0],output/(isolated?"isolated-open.png":"native-open.png"));
        std::optional<cw::PluginParameter> edited;
        const auto parameters=instrument->parameters();
        for(const auto &parameter:parameters){if(parameter.programSelector || !instrument->supportsLiveParameter(parameter.id) || !instrument->supportsParameterAutomation(parameter.id))continue;
            const double requested=parameter.value<.5?.731:.269;instrument->setParameter(parameter.id,requested);
            std::exception_ptr error;std::thread audio([&]{try{std::array<float,512> scratch{};for(unsigned block=0;block<4;++block){instrument->render(scratch.data(),256);std::this_thread::sleep_for(std::chrono::milliseconds(10));}}catch(...){error=std::current_exception();}});audio.join();if(error)std::rethrow_exception(error);pump(instrument.get(),30);check(!instrument->takeProcessingError(),"Real parameter edit failed DSP processing");
            const auto changed=instrument->parameters();const auto found=std::find_if(changed.begin(),changed.end(),[&](const auto &p){return p.id==parameter.id;});
            if(found!=changed.end() && std::isfinite(found->value) && std::abs(found->value-parameter.value)>1e-5){edited=*found;result["parameter"]={{"id",found->id},{"name",found->name},{"before",parameter.value},{"requested",requested},{"observed",found->value}};break;}
        }
        check(edited.has_value(),"No real automatable parameter edit observed");
        if(path.filename()==L"Magical8bitPlug2.vst3"){
            // Known installed test version at 96 DPI: exercise the plugin's
            // own Advanced Options control, not a host-forced viewport size.
            windows=ownedEditors(owner,true);check(windows.size()==1 && GetDpiForWindow(windows[0])==96,"Magical skin-input fixture requires one owned 96-DPI editor");RECT beforeSkin{};check(GetClientRect(windows[0],&beforeSkin),"Cannot query skin viewport before click");
            POINT screen{495,26};check(ClientToScreen(windows[0],&screen),"Cannot locate test-owned skin control");HWND target=windows[0];
            for(unsigned depth=0;depth<16;++depth){auto point=screen;check(ScreenToClient(target,&point),"Cannot map skin input");const auto child=ChildWindowFromPointEx(target,point,CWP_SKIPINVISIBLE|CWP_SKIPDISABLED|CWP_SKIPTRANSPARENT);if(!child || child==target)break;target=child;}
            auto point=screen;check(ScreenToClient(target,&point),"Cannot map final skin control");const auto location=MAKELPARAM(point.x,point.y);
            check(PostMessageW(target,WM_MOUSEMOVE,0,location) && PostMessageW(target,WM_LBUTTONDOWN,MK_LBUTTON,location) && PostMessageW(target,WM_LBUTTONUP,0,location),"Cannot send input to test-owned skin control");pump(instrument.get(),250);
            const auto values=instrument->parameters();const auto changed=std::find_if(values.begin(),values.end(),[&](const auto &p){return p.id==edited->id;});check(changed!=values.end() && std::abs(changed->value-edited->value)>1e-5,"Plugin skin click did not produce parameter feedback");edited=*changed;result["skinParameterValue"]=changed->value;
            RECT resized{};check(GetClientRect(windows[0],&resized),"Cannot query clicked plugin viewport");unsigned clicks=1;
            // The host API can set the boolean without invoking this skin's
            // layout callback. If the first click merely synchronised collapse,
            // click again from its now-explicit off state to request expansion.
            if(resized.right==beforeSkin.right && resized.bottom==beforeSkin.bottom && edited->value<.5){
                check(IsWindow(target) && PostMessageW(target,WM_MOUSEMOVE,0,location) && PostMessageW(target,WM_LBUTTONDOWN,MK_LBUTTON,location) && PostMessageW(target,WM_LBUTTONUP,0,location),"Cannot expand test-owned skin control");pump(instrument.get(),250);++clicks;
                const auto updated=instrument->parameters();const auto found=std::find_if(updated.begin(),updated.end(),[&](const auto &p){return p.id==edited->id;});check(found!=updated.end() && found->value>.5,"Skin expansion did not report its enabled parameter");edited=*found;result["skinParameterValue"]=found->value;check(GetClientRect(windows[0],&resized),"Cannot query expanded plugin viewport");
            }
            check(resized.right!=beforeSkin.right || resized.bottom!=beforeSkin.bottom,"Plugin skin did not request a different viewport");result["skinClicks"]=clicks;result["skinResize"]={{"beforeWidth",beforeSkin.right},{"beforeHeight",beforeSkin.bottom},{"width",resized.right},{"height",resized.bottom}};
        }
        windows=ownedEditors(owner,true);check(windows.size()==1 && GetClientRect(windows[0],&client),"Edited real window lost its client viewport");result["clientAfterParameter"]={{"width",client.right},{"height",client.bottom}};
        result["userResizeSupported"]=(GetWindowLongPtrW(windows[0],GWL_STYLE)&WS_THICKFRAME)!=0;
        if(result["userResizeSupported"].get<bool>()){
            RECT outer{};check(GetWindowRect(windows[0],&outer),"Cannot query owned resize bounds");const auto before=client;const auto bw=(outer.right-outer.left)-client.right,bh=(outer.bottom-outer.top)-client.bottom;auto requested=outer;requested.right+=64;requested.bottom+=32;
            SendMessageW(windows[0],WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&requested));
            const auto width=requested.right-requested.left-bw,height=requested.bottom-requested.top-bh;check(width>0 && height>0 && width<=16384 && height<=16384,"SDK returned invalid resize constraints");
            check(SetWindowPos(windows[0],nullptr,0,0,requested.right-requested.left,requested.bottom-requested.top,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE),"Owned native resize failed");pump(instrument.get(),80);check(GetClientRect(windows[0],&client),"Resized real editor lost its client");
            const bool accepted=client.right==width && client.bottom==height,rollback=client.right==before.right && client.bottom==before.bottom;
            check(accepted || rollback,"Real editor neither adopted constrained viewport nor restored old size");result["userResize"]={{"requestedWidth",width},{"requestedHeight",height},{"actualWidth",client.right},{"actualHeight",client.bottom},{"accepted",accepted},{"rolledBack",rollback}};
            result["resizeReadbackAttempts"]=readback(instrument.get(),windows[0],output/(isolated?"isolated-resized.png":"native-resized.png"));
        }
        windows=ownedEditors(owner,true);check(windows.size()==1 && IsWindowEnabled(windows[0]),"Real editor was disabled before modal test");
        const auto modalParent=windows[0];
        result["modalDirectOwnerMatches"]=GetWindow(modalParent,GW_OWNER)==owner;
        result["modalRootOwnerMatches"]=GetAncestor(modalParent,GA_ROOTOWNER)==owner;
        {
            cw::ModalPluginWindows outerModal;
            check(cw::pluginEditorModalBlocked(),"Modal did not publish owner depth");
            check(!IsWindowEnabled(modalParent),"Modal did not disable the real native/isolated editor");
            {
                cw::ModalPluginWindows innerModal;
                check(reinterpret_cast<std::uintptr_t>(GetPropW(owner,cw::pluginModalDepthProperty))==2 && !IsWindowEnabled(modalParent),"Nested modal did not preserve depth and disabled editor");
                check(!instrument->showEditor(),"Real editor reopened behind nested modal");
            }
            check(reinterpret_cast<std::uintptr_t>(GetPropW(owner,cw::pluginModalDepthProperty))==1 && !IsWindowEnabled(modalParent),"Inner modal re-enabled an outer-blocked editor");
        }
        check(!cw::pluginEditorModalBlocked() && IsWindowEnabled(modalParent) && !GetPropW(modalParent,cw::pluginModalBlockProperty),"Modal close did not restore editor enable state and token");
        check(instrument->showEditor(),"Real editor failed to reopen after modal close");pump(instrument.get(),30);
        EnableWindow(modalParent,FALSE);
        {cw::ModalPluginWindows modal;check(!IsWindowEnabled(modalParent),"Modal enabled an already disabled editor");}
        check(!IsWindowEnabled(modalParent),"Modal close enabled an originally disabled editor");EnableWindow(modalParent,TRUE);
        try{cw::ModalPluginWindows modal;check(!IsWindowEnabled(modalParent),"Exception modal did not disable editor");throw 17;}catch(int value){check(value==17,"Unexpected modal exception fixture");}
        check(!cw::pluginEditorModalBlocked() && IsWindowEnabled(modalParent),"Exception unwinding left editor disabled or modal depth stale");
        // Drop both matching release requests against the actual editor
        // process. Recovery must come from its own GUI timer, not this harness.
        DWORD editorProcess=0;GetWindowThreadProcessId(modalParent,&editorProcess);
        check(editorProcess && (isolated==(editorProcess!=GetCurrentProcessId())),"Real editor process does not match requested isolation");
        result["separateEditorProcess"]=editorProcess!=GetCurrentProcessId();
        unsigned recoveredObservers=0;
        for(bool originallyDisabled:{false,true}){
            if(originallyDisabled)EnableWindow(modalParent,FALSE);
            check(SetPropW(owner,cw::pluginModalDepthProperty,reinterpret_cast<HANDLE>(1)),"Cannot establish real lost-release modal fixture");
            struct FixtureDepth{HWND owner;~FixtureDepth(){RemovePropW(owner,cw::pluginModalDepthProperty);}}fixtureDepth{owner};
            auto service=[&](bool begin){DWORD_PTR reply=0;return SendMessageTimeoutW(modalParent,cw::pluginModalServiceMessage,begin?1:0,
                reinterpret_cast<LPARAM>(owner),SMTO_ABORTIFHUNG,3000,&reply) && reply==1;};
            check(service(true) && service(true),"Real nested modal observation did not attach");
            const auto token=GetPropW(modalParent,cw::pluginModalServiceProperty);
            check(token && !IsWindowEnabled(modalParent),"Real observer did not suspend its editor");
            pump(instrument.get(),250);
            check(GetPropW(modalParent,cw::pluginModalServiceProperty)==token && !IsWindowEnabled(modalParent),
                  "Real recovery timer released an active modal service");
            RemovePropW(owner,cw::pluginModalDepthProperty);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(GetPropW(modalParent,cw::pluginModalServiceProperty) && std::chrono::steady_clock::now()<deadline)pump(instrument.get(),10);
            check(!GetPropW(modalParent,cw::pluginModalServiceProperty) && !GetPropW(modalParent,cw::pluginModalBlockProperty) &&
                  bool(IsWindowEnabled(modalParent))==!originallyDisabled,"Real lost-release recovery did not restore the original window state");
            check(service(false) && service(false),"Real delayed releases were not idempotent after timer recovery");
            EnableWindow(modalParent,TRUE);++recoveredObservers;
        }
        result["lostReleaseRecoveries"]=recoveredObservers;
        const auto afterModal=instrument->parameters();const auto retained=std::find_if(afterModal.begin(),afterModal.end(),[&](const auto &p){return p.id==edited->id;});check(retained!=afterModal.end() && std::abs(retained->value-edited->value)<1e-6,"Modal interaction changed the edited real parameter");
        result["nestedModalVerified"]=true;result["originalDisabledPreserved"]=true;result["modalExceptionRestored"]=true;
        struct DialogProbe{HWND owner,parent;bool observed=false,blocked=false,cancelPosted=false;};
        static thread_local DialogProbe *activeDialog=nullptr;
        unsigned verifiedDialogs=0;
        for(const auto kind:{cw::FileDialogKind::ProjectOpen,cw::FileDialogKind::ProjectSave,cw::FileDialogKind::Folder}){
            DialogProbe dialogProbe{owner,modalParent};activeDialog=&dialogProbe;
            const auto timer=SetTimer(nullptr,0,100,+[](HWND,UINT,UINT_PTR, DWORD){
                if(!activeDialog || activeDialog->cancelPosted)return;
                EnumThreadWindows(GetCurrentThreadId(),+[](HWND window,LPARAM data)->BOOL{
                    auto &probe=*reinterpret_cast<DialogProbe *>(data);DWORD process=0;
                    if(GetWindowThreadProcessId(window,&process)!=GetCurrentThreadId() || process!=GetCurrentProcessId() || GetWindow(window,GW_OWNER)!=probe.owner)return TRUE;
                    wchar_t name[32]{};GetClassNameW(window,name,32);if(lstrcmpW(name,L"#32770") || !IsWindowVisible(window))return TRUE;
                    probe.observed=true;probe.blocked=cw::pluginEditorModalBlocked() && !IsWindowEnabled(probe.parent);
                    probe.cancelPosted=PostMessageW(window,WM_CLOSE,0,0)!=0;return FALSE;
                },reinterpret_cast<LPARAM>(activeDialog));
            });
            check(timer,"Cannot create owned native-dialog cancellation timer");
            struct DialogTimer{UINT_PTR timer;DialogProbe **active;~DialogTimer(){KillTimer(nullptr,timer);*active=nullptr;}}dialogTimer{timer,&activeDialog};
            // The application now uses its own file browser. Exercise a real
            // shell modal here without depending on the removed picker API.
            HRESULT dialogResult;
            {
                cw::ModalPluginWindows modal;
                Microsoft::WRL::ComPtr<IFileDialog> dialog;
                const auto &clsid=kind==cw::FileDialogKind::ProjectSave?CLSID_FileSaveDialog:CLSID_FileOpenDialog;
                check(SUCCEEDED(CoCreateInstance(clsid,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog))),"Cannot create shell dialog");
                if(kind==cw::FileDialogKind::Folder){
                    FILEOPENDIALOGOPTIONS options{};
                    check(SUCCEEDED(dialog->GetOptions(&options)) && SUCCEEDED(dialog->SetOptions(options|FOS_PICKFOLDERS)),"Cannot configure folder picker");
                }
                dialogResult=dialog->Show(owner);
            }
            check(dialogProbe.observed && dialogProbe.blocked && dialogProbe.cancelPosted,"Actual native dialog did not preserve plugin modal ownership");
            check(dialogResult==HRESULT_FROM_WIN32(ERROR_CANCELLED) && !cw::pluginEditorModalBlocked() && IsWindowEnabled(modalParent),"Native dialog cancellation did not restore plugin state");
            ++verifiedDialogs;
        }
        result["nativeDialogsCancelled"]=verifiedDialogs;
        windows=ownedEditors(owner,true);check(windows.size()==1 && PostMessageW(windows[0],WM_CLOSE,0,0),"Cannot request close on the test-owned real editor");pump(instrument.get(),80);check(ownedEditors(owner,true).empty(),"Real native close left a visible owned window");result["nativeCloseVerified"]=true;
        check(instrument->showEditor(),"Real editor refused reopening after native close");pump(instrument.get(),80);check(ownedEditors(owner,true).size()==1,"Real reopen duplicated or lost its owned window");instrument->hideEditor();pump(instrument.get(),30);check(ownedEditors(owner,true).empty(),"Real editor API hide left a visible owned window");
        cw::Document document;auto &channel=document.channels[0];channel.kind=path.extension()==L".clap"?"clap":"vst3";channel.asset=cw::pathToUtf8(path);channel.pluginState=cw::capturePluginState(*instrument);
        const auto file=output/(isolated?"isolated.cwv":"native.cwv");cw::saveProject(document,file);const auto loaded=cw::loadProject(file);check(loaded==document,"Real editor project did not roundtrip");
        instrument.reset();pump(nullptr,30);check(ownedEditors(owner,false).empty(),"Real editor window outlived its instance");
        auto restored=create(loaded.channels[0].pluginState);const auto restoredValues=restored->parameters();const auto value=std::find_if(restoredValues.begin(),restoredValues.end(),[&](const auto &p){return p.id==edited->id;});check(value!=restoredValues.end() && std::abs(value->value-edited->value)<1e-6,"Real edited parameter lost in project restoration");
        check(restored->showEditor(),"Restored real editor refused opening");pump(restored.get(),100);windows=ownedEditors(owner,true);check(windows.size()==1,"Restored real editor has invalid native ownership");result["restoredReadbackAttempts"]=readback(restored.get(),windows[0],output/(isolated?"isolated-restored.png":"native-restored.png"));restored->hideEditor();restored.reset();pump(nullptr,30);check(ownedEditors(owner,false).empty(),"Restored editor leaked an owned window");
        result["guiEditValues"]=guiEditValues;result["passed"]=true;report["cases"].push_back(std::move(result));publish();
    }report["passed"]=true;publish();
    std::cout<<(mixedDpi?"PASS real native/isolated physical mixed-DPI editor round trips\n":
        sdkDpi?"Recorded direct and isolated editor sizes after SDK DPI changes\n":
        "PASS real native/isolated SDK editor open/hide/reopen, explicit owner, host parameter edit and project restore\n");return 0;
    }catch(const std::exception &error){report["error"]=error.what();publish();throw;}
}
int main(int argc,char **argv){try{
    if(argc==5){
        const std::string_view mode=argv[2];
        if(mode=="--real" || mode=="--mixed-dpi" || mode=="--sdk-dpi"){
            const auto probe=mode=="--mixed-dpi"?RealEditorProbe::MixedDpi:
                mode=="--sdk-dpi"?RealEditorProbe::SdkDpi:RealEditorProbe::Lifecycle;
            return realEditors(std::filesystem::absolute(cw::pathFromUtf8(argv[1])),
                std::filesystem::absolute(cw::pathFromUtf8(argv[3])),
                std::filesystem::absolute(cw::pathFromUtf8(argv[4])),probe);
        }
    }
    const bool directOnly=argc==3 && std::string_view(argv[2])=="--direct-control";
    check(argc==2 || directOnly,"Expected lifecycle fixture");
    const auto unscaledSkin=magicalSkinAdvancedPoint(640);
    const auto skinAt125Percent=magicalSkinAdvancedPoint(800);
    const auto skinAt150Percent=magicalSkinAdvancedPoint(960);
    check(unscaledSkin.x==495 && unscaledSkin.y==26 &&
          skinAt125Percent.x==619 && skinAt125Percent.y==33 &&
          skinAt150Percent.x==743 && skinAt150Percent.y==39,
          "Magical8bitPlug2 coordinates did not follow the negotiated viewport width");
    const auto path=std::filesystem::absolute(cw::pathFromUtf8(argv[1]));
    cw::SharedLibrary module(path);
    auto control=reinterpret_cast<std::uintptr_t(*)(unsigned,unsigned)>(module.symbol("cw_test_editor"));
    check(control,"Missing fixture control");const bool clap=path.extension()==".clap";
#ifdef _WIN64
    // A directly loaded editor lives on its SDK thread, but the top-level
    // host window still belongs to the application on the calling thread.
    if(directOnly){
        using namespace std::chrono_literals;
        using Result=cw::PluginEditorOpenResult;
        struct Modal {
            std::promise<void> entered,release;
            bool timedOut=false;
            static LRESULT CALLBACK proc(HWND window,UINT message,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR ref){
                if(message!=WM_APP+71)return DefSubclassProc(window,message,w,l);
                RemoveWindowSubclass(window,proc,id);
                auto &gate=*reinterpret_cast<Modal *>(ref);
                gate.entered.set_value();
                gate.timedOut=gate.release.get_future().wait_for(2s)!=std::future_status::ready;
                return 0;
            }
        } modal;
        const auto owner=CreateWindowExW(0,L"STATIC",L"Direct editor owner",WS_OVERLAPPEDWINDOW,
                                        0,0,640,480,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(owner,"Cannot create direct editor owner");
        struct Owner {HWND window;~Owner(){cw::setApplicationWindowOwner(nullptr);DestroyWindow(window);}} scope{owner};
        cw::setApplicationWindowOwner(owner);
        cw::DirectPluginThread thread;
        thread.start();
        {
            // Post the burst on the owner itself so the loop can only start
            // draining once every request is present. A steady supply of
            // controller feedback must not overtake an editor-open request.
            struct HiddenControl final : cw::DirectPluginOwner {
                explicit HiddenControl(cw::DirectPluginThread &sdk):cw::DirectPluginOwner(sdk){}
                void update(unsigned &value,unsigned next){
                    queueFeedback([&value,next]{value=next;});
                }
            } a(thread),b(thread);
            unsigned value=0;
            std::future<unsigned> open,tail;
            thread.invoke([&]{
                a.update(value,1);
                open=thread.submit([&]{return value;});
                b.update(value,2);
                tail=thread.submit([&]{return value;});
            });
            const auto atOpen=open.get();
            const auto atTail=tail.get();
            check(atOpen==1 && atTail==2,"Queued editor work overtaken by later parameter feedback");
        }
        struct Hidden : cw::IInstrument {
            std::vector<cw::PluginParameter> parameters() override {
                check(cw::DirectPluginThread::current(),"Parameter query escaped the SDK thread");
                return {{1,"Visible",.25},{2,"Hidden",.5,false,true},{3,"Other",.75,false,true}};
            }
            bool noteOn(std::uint64_t,double,double) override{return false;}
            void noteOff(std::uint64_t) override{}
            void releaseAllNotes(std::uint64_t) override{}
            void silence() override{}
            void render(float *,int) override{}
            std::size_t logicalVoices() const override{return 0;}
        };
        {
            auto probe=thread.invoke([]{return cw::makeNativeReceiver<Hidden>();});
            const auto gui=GetCurrentThreadId();
            const auto visible=probe->displayParameters(false,[&](std::uint32_t id){
                check(GetCurrentThreadId()==gui,"Hidden parameter interaction escaped the application GUI");
                return id==2;
            });
            check(visible.size()==2 && visible.back().id==2,"Lost the active hidden parameter");
        }
        {
            // Stall inside an already claimed editor tick, like a VST2
            // effEditIdle that opens a modal window on the SDK thread.
            struct SlowEditor : Hidden {
                std::promise<void> entered,release;
                unsigned ticks=0;
                bool visible=false,timedOut=false;
                bool needsEditorIdle() const noexcept {return true;}
                bool showEditor() override {visible=true;return true;}
                bool editorVisible() const noexcept override {return visible;}
                void mainThreadTick() override {
                    check(cw::DirectPluginThread::current(),"Idle callback escaped its SDK owner");
                    if(++ticks==1){
                        entered.set_value();
                        timedOut=release.get_future().wait_for(3s)!=std::future_status::ready;
                        visible=false;
                    }else if(ticks==2)throw std::runtime_error("Idle callback failed");
                }
            };
            auto probe=thread.invoke([]{return cw::makeNativeReceiver<SlowEditor>();});
            check(probe->showEditor(),"Cannot open slow test editor");
            cw::DirectEditorFrame frame;
            const auto poll=[&]{frame.poll([&]{probe->mainThreadTick();});};
            poll();
            const auto started=probe->entered.get_future().wait_for(2s);
            for(int i=0;i<32;++i)poll();
            const auto visible=probe->editorVisible();
            probe->release.set_value();
            thread.submit([]{}).get();
            check(started==std::future_status::ready && !probe->timedOut && probe->ticks==1 &&
                  visible && !probe->editorVisible(),"Claimed editor idle blocked the GUI, piled up or lost a close");
            poll();
            bool reported=false;
            try{probe->mainThreadTick();}
            catch(const std::runtime_error &e){reported=std::string_view(e.what())=="Idle callback failed";}
            check(reported && probe->ticks==2,"Explicit tick lost an earlier editor error");
            probe->mainThreadTick();
            check(probe->ticks==3,"Explicit tick failed to recover synchronously");
        }
        {
            auto source=thread.invoke([&]{return cw::makePlaybackPlugin(path,48000,0,{},256);});
            const auto gain=clap?0u:1002u;
            check(!source->setLiveParameter(UINT32_MAX,.75),"Unknown live parameter reported success");
            // No audio consumer yet. Alternate VST3 IDs so adjacent gesture
            // points cannot coalesce. Both adapters have 127 usable entries.
            for(unsigned i=0;i<127;++i){
                const auto id=!clap && i%2 ? gain+1 : gain;
                check(source->setLiveParameter(id,i%2 ? .5 : 0.),
                      "A valid live edit was rejected before the queue filled");
            }
            check(!source->setLiveParameter(gain,.75),"Full live parameter queue reported success");
            const auto displayed=[&](double value){
                return std::ranges::any_of(source->displayParameters(true,{}),[&](const auto &p){
                    return p.id==gain && p.value==value;
                });
            };
            check(displayed(0.),"Rejected live value replaced the last accepted edit");
            std::array<float,128> audio{};
            source->render(audio.data(),64);
            source->mainThreadTick();
            check(!source->takeProcessingError() && displayed(0.) && source->setLiveParameter(gain,.25),
                  "Direct parameter readback or retry failed after draining the queue");
            source->render(audio.data(),64);
            source->stopProcessing();
            source->mainThreadTick();
            check(!source->takeProcessingError() && displayed(.25),"Retried live edit did not reach the controller");
        }
        auto plugin=thread.invoke([&]{return cw::makePlaybackPlugin(path,48000,0,{},256);});
        check(cw::directPluginOwner(*plugin)==&thread,"Plugin lost its SDK owner");
        const auto awaitEditor=[&]{
            const auto deadline=std::chrono::steady_clock::now()+3s;
            while(std::chrono::steady_clock::now()<deadline){
                MSG message{};
                while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                const auto result=plugin->pollEditorOpen();
                if(result!=Result::Pending)return result;
                std::this_thread::sleep_for(1ms);
            }
            return Result::Pending;
        };
        control(0,1);
        check(plugin->requestEditorOpen()==Result::Pending && awaitEditor()==Result::Failed && !plugin->editorVisible(),
              "Direct editor creation failure was not reported");
        control(0,0);
        for(int repeat=0;repeat<3;++repeat){
            if(repeat==0){
                check(plugin->requestEditorOpen()==Result::Pending && awaitEditor()==Result::Opened,
                      "Direct editor did not retry asynchronously");
            }else check(plugin->showEditor(),"Direct editor would not open");
            check(plugin->editorVisible(),"Direct editor visibility lagged behind the open result");
            plugin->mainThreadTick();
            const auto windows=ownedEditors(owner,true);
            check(windows.size()==1 && plugin->editorVisible(),"Wrong owner or duplicate direct editor");
            check(GetWindowThreadProcessId(windows.front(),nullptr)!=GetCurrentThreadId(),
                  "Direct editor unexpectedly created on the application thread");
            if(repeat==0){
                thread.invoke([&]{SendMessageW(windows.front(),WM_CLOSE,0,0);});
                plugin->mainThreadTick();
                check(!plugin->editorVisible() && ownedEditors(owner,true).empty(),"Native close left a stale direct editor");
            }else if(repeat==1){
                plugin->hideEditor();
                check(!plugin->editorVisible() && ownedEditors(owner,true).empty(),"Direct editor remained visible");
            }
        }
        const auto window=ownedEditors(owner,true).front();
        plugin->hideEditor();
        std::optional<cw::PluginParameter> prior;
        for(int attempt=0;!prior && attempt<10;++attempt){
            const cw::PluginParameterDisplay display(*plugin,false,{});
            if(display.fresh && !display.values.empty())prior=display.values.front();
            else std::this_thread::sleep_for(1ms);
        }
        check(prior.has_value(),"Cannot seed the parameter panel before an editor stall");
        {
            struct ModalDisplay final : Hidden,cw::DirectPluginOwner {
                explicit ModalDisplay(cw::DirectPluginThread &thread):cw::DirectPluginOwner(thread){}
                unsigned reads=0;
                std::vector<cw::PluginParameter> parameters() override {
                    ++reads;
                    return Hidden::parameters();
                }
            } deferred(thread);
            // Hold the actual editor's window procedure, outside the task queue,
            // just as a native menu or window drag would occupy its SDK loop.
            check(thread.invoke([&]{return SetWindowSubclass(window,Modal::proc,1,reinterpret_cast<DWORD_PTR>(&modal));}) &&
                  PostMessageW(window,WM_APP+71,0,0) && modal.entered.get_future().wait_for(2s)==std::future_status::ready,
                  "Cannot hold the direct editor message loop");
            const cw::PluginParameterDisplay unavailable(deferred,false,{});
            unsigned callbacks=0;
            const bool hiddenWhileBusy=!plugin->editorVisible();
            for(int i=0;i<64;++i){
                cw::DirectEditorFrame frame;
                frame.poll([&]{
                    thread.pollEditor([&]{++callbacks;});
                    plugin->mainThreadTick();
                    plugin->setEditorAppearance({});
                    (void)plugin->takePresetMenuRequest();
                });
            }
            const cw::PluginParameterDisplay held(*plugin,false,{});
            const bool retained=!held.fresh && !held.values.empty() && held.values.front().id==prior->id &&
                                held.values.front().value==prior->value;
            const auto pending=plugin->requestEditorOpen();
            const auto duplicate=plugin->requestEditorOpen();
            const auto reply=plugin->pollEditorOpen();
            plugin->cancelEditorOpen();
            modal.release.set_value();
            // A FIFO job runs after the cancelled open. No frame callback may
            // survive its caller or cause a delayed redraw/open on the owner.
            thread.submit([]{}).get();
            check(!unavailable.fresh && !deferred.reads,"A timed-out parameter read ran after the native modal loop");
            check(!modal.timedOut && hiddenWhileBusy && !callbacks && retained && pending==Result::Pending && duplicate==pending &&
                  reply==pending && !plugin->editorVisible(),"Busy SDK blocked the UI or replayed a cancelled request");
        }
        check(plugin->requestEditorOpen()==Result::Pending && awaitEditor()==Result::Opened,
              "Direct editor remained blocked after cancelling a queued open");
        check(!clap || !control(32,0),"Direct CLAP editor escaped its SDK owner");
        plugin.reset();
        check(ownedEditors(owner,false).empty() && thread.idle(),"Direct editor leaked after removal");
        // Destruction can overtake a queued open when retirement happens
        // on the SDK owner itself. The queued task must not touch freed memory.
        const auto created=control(1,0);
        thread.invoke([&]{
            auto retiring=cw::makePlaybackPlugin(path,48000,0,{},256);
            check(retiring->requestEditorOpen()==Result::Pending,"Cannot queue a retiring editor");
        });
        thread.submit([]{}).get();
        check(control(1,0)==created && ownedEditors(owner,false).empty(),"A retired editor was recreated");
        if(clap){
            auto other=thread.invoke([&]{return cw::makePlaybackPlugin(path,48000,0,{},256);});
            control(26,8192); // Floating only. The plugin refuses set_transient.
            check(other->showEditor(),"Cannot open the other floating CLAP instance");
            const auto sibling=reinterpret_cast<HWND>(control(35,0));
            auto source=thread.invoke([&]{return cw::makePlaybackPlugin(path,48000,0,{},256);});
            check(source->showEditor() && source->editorVisible(),"Floating CLAP window was not reported open");
            const auto window=reinterpret_cast<HWND>(control(35,0));
            const auto capture=[&]{return thread.invoke([&]{return cw::capturePluginState(*source);});};
            const auto original=capture();
            check(IsWindowVisible(window) && !GetWindow(window,GW_OWNER) && !control(37,0),
                  "An ordinary save hid the floating editor");
            {
                cw::PluginGraphInputGuard guard;
                control(0,6);
                bool refused=false;
                try{(void)capture();}catch(const std::runtime_error &){refused=true;}
                control(0,0);
                check(refused && IsWindowVisible(window) && source->editorVisible(),
                      "A rejected floating hide permitted capture or lost the editor");
                check(capture()==original && !IsWindowVisible(window) && !source->editorVisible() &&
                      IsWindowVisible(sibling),"Graph capture did not suspend just the selected floating editor");
                check(control(21,0),"Cannot request show during graph capture");
                source->mainThreadTick();
                check(!IsWindowVisible(window) && control(36,0)==1,"Floating CLAP reopened during capture");
            }
            {
                cw::ModalPluginWindows modal;
                source->mainThreadTick();
                check(!IsWindowVisible(window),"Floating CLAP reopened over an active dialog");
            }
            source->mainThreadTick();source->mainThreadTick();
            check(IsWindowVisible(window) && source->editorVisible() && control(36,0)==2,
                  "Retained floating CLAP did not resume exactly once");
            {
                cw::PluginGraphInputGuard guard;
                (void)capture();
            }
            control(0,4); // Refuse the first show after graph resume.
            source->mainThreadTick();source->mainThreadTick();
            control(0,0);
            check(control(36,0)==3 && !source->editorVisible() && source->showEditor(),
                  "A refused floating resume retried automatically or blocked a manual retry");
            for(unsigned action:{22u,23u}){
                const auto shows=control(36,0);
                {
                    cw::PluginGraphInputGuard guard;
                    (void)capture();
                    check(control(action,0),"Cannot queue a floating hide or close");
                }
                source->mainThreadTick();
                check(!source->editorVisible() && !IsWindowVisible(window) && control(36,0)==shows,
                      "Floating hide or close reopened the suspended window");
                check(source->showEditor(),"Manual reopen failed after a floating hide or close");
            }
            const auto destroys=control(2,0),hides=control(37,0);
            {
                cw::PluginGraphInputGuard guard;
                check(control(23,1) && capture()==original,"Cannot capture after plugin-side destruction");
            }
            source->mainThreadTick();
            check(!IsWindow(window) && !source->editorVisible() && control(2,0)==destroys+1 &&
                  control(37,0)==hides && !control(32,0),"Destroyed floating GUI was reused or left its SDK owner");
            control(26,0);
        }
        return 0;
    }
#else
    check(!directOnly,"The direct editor probe requires a Win64 host");
#endif
    for(unsigned fault:std::vector<unsigned>{3,2,1,4}){
        if(!clap && fault==4)continue; // VST3 has attached(), not a separate show().
        {
            auto instrument=cw::makePlugin(path,48000,0,{});control(0,fault);
            check(!instrument->showEditor(),"Injected SDK failure was accepted");
            check(!visibleParents(),"Failed editor creation left a visible empty host window");
            check(!control(3,0),"Host exposed an unattached editor window");
            check(!control(5,0),"Failed VST3 setFrame retained the host frame");
            control(0,0);check(instrument->showEditor(),"Editor did not recover after failed creation");
            auto parent=reinterpret_cast<HWND>(control(4,0));
            check(parent && IsWindow(parent) && IsWindowVisible(parent) && visibleParents()==1,"Successful editor was not visible exactly once");
            instrument->hideEditor();check(!visibleParents(),"Hide left the editor visible");
            const auto creates=control(1,0);check(instrument->showEditor() && control(1,0)==creates,"Ordinary reopen recreated the SDK GUI");
            MONITORINFO monitor{};monitor.cbSize=sizeof(monitor);
            check(GetMonitorInfoW(MonitorFromWindow(parent,MONITOR_DEFAULTTONEAREST),&monitor),
                  "Cannot query editor work area before recreation");
            const POINT anchor{monitor.rcWork.left+24,monitor.rcWork.top+36};
            check(SetWindowPos(parent,nullptr,anchor.x,anchor.y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE),
                  "Cannot move editor before recreation");
            RECT placed{};check(GetWindowRect(parent,&placed) && placed.left==anchor.x && placed.top==anchor.y,
                  "Editor was not moved to the test position");
            check(DestroyWindow(parent)!=0,"Fixture could not destroy its own native parent");
            check(instrument->showEditor(),"Editor did not rebuild after native parent destruction");
            parent=reinterpret_cast<HWND>(control(4,0));
            check(IsWindow(parent) && IsWindowVisible(parent) && control(1,0)==creates+1,"Rebuild reused a destroyed parent or stale SDK view");
            RECT restored{};
            check(GetWindowRect(parent,&restored) && restored.left==placed.left && restored.top==placed.top,
                  "Recreated SDK editor lost its previous position");
            check(!control(3,0),"Recreated host was visible before attaching the SDK view");
            if(clap){control(0,4);check(!instrument->showEditor() && !visibleParents(),"Failed reopen left a visible editor");control(0,0);check(instrument->showEditor(),"Show refusal prevented later reopening");}
        }
        check(!visibleParents() && control(1,0)==control(2,0) && !control(5,0),"Editor resources or frame callbacks outlived their owner");
    }
    if(clap){
        control(0,0);control(26,0);
        auto metadata=reinterpret_cast<unsigned(*)(unsigned,unsigned)>(module.symbol("cw_test_parameter_metadata"));
        check(metadata,"Missing parameter metadata fault fixture");
        for(unsigned fault=1;fault<=7;++fault){
            metadata(fault,0);bool rejected=false;
            try{auto invalid=cw::makePlugin(path,48000,0,{});}catch(const std::exception &){rejected=true;}
            check(rejected,"Invalid initial CLAP metadata was accepted");
            if(fault<=2)check(metadata(0,1)==1 && !metadata(0,2),"Oversized CLAP count reached unbounded info enumeration");
        }
        metadata(0,0);
        auto stable=cw::makePlugin(path,48000,0,{});const auto initial=stable->parameters();
        check(initial.size()==1 && stable->supportsParameterAutomation(initial[0].id),"Metadata recovery baseline missing");
        for(unsigned fault=1;fault<=10;++fault){
            metadata(fault,0);bool rejected=false;
            // Invalidate the cached catalog before exercising structural snapshot errors.
            if(fault<=7){
                rejected=false;try{(void)stable->refreshStoppedMetadata();}catch(const std::exception &){rejected=true;}
                check(rejected && stable->supportsParameterAutomation(initial[0].id),"Failed stopped rescan erased prepared automation metadata");
            }
            rejected=false;try{(void)stable->parameters();}catch(const std::exception &){rejected=true;}
            check(rejected && stable->supportsParameterAutomation(initial[0].id),"Failed CLAP snapshot published partial metadata");
            metadata(0,0);check(stable->refreshStoppedMetadata() && stable->parameters()[0].value==initial[0].value,"CLAP metadata retry did not recover");
        }
        stable->setParameter(initial[0].id,.25);(void)stable->saveState();
        check(std::abs(stable->parameters()[0].value-.25)<1e-6 && !control(32,0),"Metadata recovery broke active audio-thread flush or main-thread SDK queries");
        stable.reset();metadata(0,0);
        std::cout<<"PASS CLAP bounded/transactional metadata: 7 initial faults, 10 snapshot faults, 7 stopped rescans, retry and active flush with main-only queries\n";
        auto instrument=cw::makePlugin(path,48000,0,{});control(26,0);
        const auto parameters=instrument->parameters();check(parameters.size()==1,"CLAP owner parameter query failed");
        bool foreignQueryRejected=false,foreignEditRejected=false;
        std::thread foreignParameters([&]{
            try{(void)instrument->parameters();}catch(const std::exception &e){foreignQueryRejected=std::string(e.what())=="CLAP parameter query requires owner thread";}
            try{instrument->setParameter(parameters[0].id,.25);}catch(const std::exception &e){foreignEditRejected=std::string(e.what())=="CLAP parameter edit requires owner thread";}
        });foreignParameters.join();
        check(foreignQueryRejected && foreignEditRejected && !control(32,0) && instrument->parameters()[0].value==parameters[0].value,"Foreign CLAP parameter calls entered SDK or changed state");
        auto packed=[](unsigned w,unsigned h){return w|(h<<16);};
        HWND parent=nullptr;auto viewport=[&](unsigned w,unsigned h){RECT r{};return parent && GetClientRect(parent,&r) && r.right==int(w) && r.bottom==int(h);};
        auto both=[&](unsigned w,unsigned h){return viewport(w,h) && control(25,0)==packed(w,h);};
        auto async=[&](unsigned action,unsigned value){std::uintptr_t result=0;std::thread producer([&]{result=control(action,value);});producer.join();return result;};
        check(!async(20,packed(700,350)) && !async(21,0) && !async(22,0),"Inactive CLAP GUI accepted asynchronous requests");
        control(0,5);check(!instrument->showEditor() && !visibleParents(),"Queued creation-failure fixture unexpectedly opened");control(0,0);check(instrument->showEditor(),"CLAP GUI failed to retry queued creation refusal");parent=reinterpret_cast<HWND>(control(4,0));instrument->mainThreadTick();check(both(640,320) && IsWindowVisible(parent),"Failed GUI generation polluted its replacement");
        check(async(20,packed(720,360)) && viewport(640,320),"Background CLAP resize was not deferred");instrument->mainThreadTick();check(both(720,360),"Background CLAP resize did not apply on owner");
        check(async(22,0) && IsWindowVisible(parent),"Background hide executed before owner tick");instrument->mainThreadTick();check(!IsWindowVisible(parent),"Background hide not applied");check(async(21,0),"Background show rejected active GUI");instrument->mainThreadTick();check(IsWindowVisible(parent),"Background show not applied");
        check(!async(20,packed(0,300)) && !async(20,packed(17000,300)) && both(720,360),"Malformed background resize changed viewport");
        // All three messages belong to the old generation and must be ignored
        // when parent destruction is followed by immediate manual recreation.
        check(async(20,packed(900,500)) && async(22,0) && async(23,1),"Cannot queue old-generation fixture messages");control(26,256);const auto created=control(1,0);check(DestroyWindow(parent) && instrument->showEditor(),"CLAP parent rebuild failed");parent=reinterpret_cast<HWND>(control(4,0));instrument->mainThreadTick();check(control(1,0)==created+1 && both(640,320) && IsWindowVisible(parent) && !control(30,0),"Old-generation or destroy-reentrant requests affected new GUI");
        check(async(23,1),"Cannot close live fixture GUI");instrument->mainThreadTick();check(!IsWindowVisible(parent) && !async(21,0) && !async(20,packed(800,400)),"Destroyed GUI still accepted requests");check(instrument->showEditor(),"Manual reopen after destroyed notification failed");parent=reinterpret_cast<HWND>(control(4,0));instrument->mainThreadTick();check(both(640,320) && IsWindowVisible(parent),"Destroyed notification leaked into next GUI");
        control(26,0);check(async(20,packed(720,360)) && control(20,packed(800,400)) && both(800,400),"Cannot stage synchronous-over-queued resize");instrument->mainThreadTick();check(both(800,400),"Older queued CLAP resize overwrote newer accepted synchronous request");
        auto mode=[&](unsigned flags){control(26,0);check(control(20,packed(640,320)),"Cannot reset CLAP size fixture");control(26,flags);control(24,0);instrument->mainThreadTick();};
        auto osSize=[&](unsigned w,unsigned h){RECT r{},client{};check(GetWindowRect(parent,&r) && GetClientRect(parent,&client),"Cannot measure CLAP native borders");check(SetWindowPos(parent,nullptr,0,0,int(w)+r.right-r.left-client.right,int(h)+r.bottom-r.top-client.bottom,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE),"Cannot apply own CLAP native size");};
        mode(1);osSize(800,500);check(both(800,320),"Horizontal-only CLAP changed locked height");
        mode(2);osSize(800,500);check(both(640,500),"Vertical-only CLAP changed locked width");
        mode(4);osSize(800,340);check(both(800,450),"CLAP aspect constraint not applied to system resize");
        mode(8);check(!(GetWindowLongPtrW(parent,GWL_STYLE)&WS_THICKFRAME),"Both-locked CLAP retained resize border");osSize(800,450);check(both(640,320) && control(20,packed(720,360)) && both(720,360),"Locked user resize blocked plugin layout or failed rollback");
        mode(2|16);osSize(800,500);check(both(640,320),"Invalid adjust_size escaped a locked-axis constraint");
        mode(32);const auto sets=control(27,0);osSize(800,400);check(both(640,320) && control(27,0)==sets+2,"CLAP set_size refusal did not roll back host and plugin");
        mode(64);osSize(800,400);check(viewport(800,400) && control(25,0)==packed(816,408),"Reentrant CLAP request was not queued during size commit");instrument->mainThreadTick();check(both(816,408),"Reentrant CLAP size was lost");
        mode(2048);const auto scales=control(28,0);osSize(800,400);check(control(28,0)==scales,"CLAP DPI reentry ran inside size transaction");instrument->mainThreadTick();check(control(28,0)==scales+1 && control(29,0)==1500,"Deferred CLAP DPI was not applied");
        control(26,512);check(async(20,packed(680,340)),"Cannot stage old-DPI request");RECT outer{};GetWindowRect(parent,&outer);const auto attempts=control(28,0);SendMessageW(parent,WM_DPICHANGED,MAKELONG(168,168),reinterpret_cast<LPARAM>(&outer));check(control(28,0)==attempts+1 && control(29,0)==1500,"CLAP scale refusal fixture failed");instrument->mainThreadTick();check(both(680,340),"Refused scale discarded queued resize");SendMessageW(parent,WM_DPICHANGED,MAKELONG(168,168),reinterpret_cast<LPARAM>(&outer));check(control(28,0)==attempts+2 && control(29,0)==1750,"Refused CLAP scale could not retry");
        control(26,1024);check(async(20,packed(600,330)),"Cannot queue pre-scale size");SendMessageW(parent,WM_DPICHANGED,MAKELONG(192,192),reinterpret_cast<LPARAM>(&outer));instrument->mainThreadTick();check(both(760,380) && control(29,0)==2000,"Old DPI request replaced scale callback's new layout");
        mode(4096);
        check(async(34,packed(760,380)) && both(640,320),"Cannot queue original CLAP size without changing its viewport");
        SendMessageW(parent,WM_DPICHANGED,MAKELONG(180,180),reinterpret_cast<LPARAM>(&outer));
        check(control(29,0)==1875 && both(640,320),"CLAP repeated-size request bypassed the scale transaction");
        instrument->mainThreadTick();
        check(viewport(760,380),"CLAP lost identical resize reissued during DPI negotiation");
        mode(1024);
        ShowWindow(parent,SW_MINIMIZE);
        check(IsIconic(parent),"CLAP editor did not minimize before its DPI change");
        SendMessageW(parent,WM_DPICHANGED,MAKELONG(216,216),0);
        instrument->mainThreadTick();
        check(IsIconic(parent) && control(29,0)==2250 && control(25,0)==packed(760,380),
              "CLAP scale-driven resize did not preserve minimized state or commit its SDK size");
        check(instrument->showEditor() && !IsIconic(parent) && both(760,380),
              "CLAP reopening did not apply its postponed scale-driven size");
        mode(2048);osSize(800,400);check(DestroyWindow(parent) && instrument->showEditor(),"Cannot recreate GUI with deferred old-generation DPI");parent=reinterpret_cast<HWND>(control(4,0));const auto freshScales=control(28,0);instrument->mainThreadTick();check(both(640,320) && control(29,0)==1000 && control(28,0)==freshScales,"Old GUI deferred DPI changed its replacement");
        control(26,0);
        std::cerr<<"CLAP contention: starting 4 producers and 16 native recreations\n";
        std::atomic<bool> startRequests{false};std::atomic<unsigned> acceptedRequests{0};std::array<std::thread,4> producers;
        for(unsigned index=0;index<producers.size();++index)producers[index]=std::thread([&,index]{while(!startRequests.load(std::memory_order_acquire))std::this_thread::yield();for(unsigned i=0;i<1024;++i){if(control(34,packed(640+index*16+(i%4)*8,320+index*8)))acceptedRequests.fetch_add(1,std::memory_order_relaxed);std::this_thread::yield();}});
        startRequests.store(true,std::memory_order_release);
        bool rebuilds=true;for(unsigned i=0;i<16;++i){instrument->mainThreadTick();if(!DestroyWindow(parent) || !instrument->showEditor()){rebuilds=false;break;}parent=reinterpret_cast<HWND>(control(4,0));std::cerr<<"CLAP contention: recreated "<<i+1<<"/16\n";}
        for(auto &producer:producers)producer.join();
        std::cerr<<"CLAP contention: joined; accepted "<<acceptedRequests.load()<<" requests\n";
        check(rebuilds && acceptedRequests.load()>0,"Concurrent CLAP request/recreation fixture did not exercise live GUI");instrument->mainThreadTick();
        check(control(20,packed(700,350)),"Final CLAP owner size rejected after contention");instrument->mainThreadTick();check(both(700,350),"Concurrent old request survived final synchronous size");
        check(!control(32,0),"CLAP SDK GUI/parameter method ran on request producer thread");instrument.reset();check(control(1,0)==control(2,0) && !visibleParents(),"CLAP transaction tests leaked SDK GUI resources");
        std::cout<<"PASS CLAP GUI transactions: inactive/stale generations, creation retry, destruction reentry, async/sync ordering, locked axes/aspect, refusal rollback and DPI reentry\n";
    }
    if(!clap){
        control(0,0);control(8,0);auto instrument=cw::makePlugin(path,48000,0,{});check(instrument->showEditor(),"Resize fixture failed opening");const auto parent=reinterpret_cast<HWND>(control(4,0));
        auto packed=[](unsigned width,unsigned height){return width|(height<<16);};
        auto size=[&](unsigned width,unsigned height){RECT rect{};return GetClientRect(parent,&rect) && rect.right==int(width) && rect.bottom==int(height) && control(12,0)==packed(width,height);};
        auto calls=control(7,0);control(8,1);check(control(6,packed(700,350))==0 && size(700,350) && control(7,0)==calls+1,"Prepublished VST3 resize skipped onSize");
        calls=control(7,0);control(8,3);check(control(6,packed(800,400))!=0 && size(700,350) && control(7,0)==calls+2,"Refused prepublished VST3 resize did not restore real client and view");
        calls=control(7,0);control(8,4);check(control(6,packed(720,360))==0 && size(720,360) && control(9,0)==0 && control(7,0)==calls+1,"Identical recursive VST3 resize was not idempotent");
        calls=control(7,0);control(8,8);check(control(6,packed(730,370))==0 && size(730,370) && control(9,0)!=0 && control(7,0)==calls+1,"Conflicting recursive VST3 resize started another transaction");
        control(8,0);calls=control(7,0);check(control(6,packed(0,300))!=0 && control(6,packed(65535,300))!=0 && size(730,370) && control(7,0)==calls,"Invalid dimensions changed VST3 viewport");
        std::uintptr_t foreign=0;std::thread caller([&]{foreign=control(6,packed(760,380));});caller.join();check(foreign!=0 && size(730,370) && control(7,0)==calls,"Foreign-thread resize modified the GUI");
        RECT outer{};GetWindowRect(parent,&outer);const int bw=(outer.right-outer.left)-730,bh=(outer.bottom-outer.top)-370;
        control(8,32);auto proposed=outer;proposed.right+=13;proposed.bottom+=7;SendMessageW(parent,WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&proposed));
        check(proposed.left==outer.left && proposed.top==outer.top && proposed.right-proposed.left-bw==744 && proposed.bottom-proposed.top-bh==380,"Native resize ignored VST3 grid constraints");
        SetWindowPos(parent,nullptr,0,0,proposed.right-proposed.left,proposed.bottom-proposed.top,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);check(size(744,380),"Native constrained size did not reach SDK view");
        control(8,0);SetWindowPos(parent,nullptr,0,0,900+bw,500+bh,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);check(size(744,380),"Fixed VST3 view accepted an unconstrained OS resize");
        const auto scales=control(10,0);control(8,16);check(control(6,packed(752,384))==0 && control(10,0)==scales,"DPI reentry was applied inside resize transaction");instrument->mainThreadTick();check(control(10,0)==scales+1 && control(11,0)==1500,"Deferred DPI did not reach SDK on next main tick");
        control(8,64);GetWindowRect(parent,&outer);const auto attempts=control(10,0);SendMessageW(parent,WM_DPICHANGED,MAKELONG(168,168),reinterpret_cast<LPARAM>(&outer));check(control(10,0)==attempts+1 && control(11,0)==1500,"Scale refusal fixture did not reject first notification");
        SendMessageW(parent,WM_DPICHANGED,MAKELONG(168,168),reinterpret_cast<LPARAM>(&outer));check(control(10,0)==attempts+2 && control(11,0)==1750,"Refused VST3 scale factor was cached as accepted and could not retry");
        control(8,0);
        ShowWindow(parent,SW_MINIMIZE);
        SendMessageW(parent,WM_DPICHANGED,MAKELONG(192,192),0);
        check(IsIconic(parent) && control(11,0)==2000 && control(6,packed(768,408))==0 &&
              IsIconic(parent) && control(12,0)==packed(768,408),
              "Minimized VST3 DPI/resize request did not commit its SDK size");
        control(8,3);
        check(control(6,packed(860,430))!=0 && IsIconic(parent) && control(12,0)==packed(768,408),
              "Refused minimized VST3 resize lost the accepted viewport");
        control(8,0);
        check(instrument->showEditor() && !IsIconic(parent) && size(768,408),
              "VST3 reopening did not apply the last accepted minimized viewport");
        instrument.reset();check(!visibleParents() && control(1,0)==control(2,0) && !control(5,0),"Resize tests leaked view/frame resources");
        std::cout<<"PASS VST3 resize: prepublication rollback, recursive requests, dimensions/thread guards, OS constraints, deferred DPI and refused-scale retry\n";
    }
    if(!clap){
        const auto owner=CreateWindowExW(0,L"STATIC",L"Centweave input acceptance owner",WS_OVERLAPPEDWINDOW,0,0,640,480,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);check(owner,"Cannot create input acceptance owner");
        struct InputOwner{HWND window;~InputOwner(){cw::setApplicationWindowOwner(nullptr);DestroyWindow(window);}}inputOwner{owner};cw::setApplicationWindowOwner(owner);
        control(0,0);control(8,0);auto instrument=cw::makePlugin(path,48000,0,{});check(instrument->showEditor(),"Input fixture failed opening");
        const auto parent=reinterpret_cast<HWND>(control(4,0)),child=reinterpret_cast<HWND>(control(63,0));check(IsWindow(child) && GetAncestor(child,GA_ROOT)==parent,"Missing input fixture child");
        BYTE originalKeys[256]{};check(GetKeyboardState(originalKeys),"Cannot capture thread keyboard state");struct RestoreKeys{BYTE *state;~RestoreKeys(){SetKeyboardState(state);}}restoreKeys{originalKeys};BYTE neutralKeys[256]{};check(SetKeyboardState(neutralKeys),"Cannot neutralize test thread keyboard state");
        auto post=[&](UINT message,WPARAM w,LPARAM l=1){check(PostMessageW(child,message,w,l),"Cannot queue owned child input");};
        auto drain=[&]{MSG message{};unsigned count=0;while(PeekMessageW(&message,child,0,0,PM_REMOVE)){check(++count<128,"Owned child message loop did not converge");TranslateMessage(&message);DispatchMessageW(&message);}};
        control(50,1);post(WM_KEYDOWN,VK_F4);MSG peek{};check(PeekMessageW(&peek,child,0,0,PM_NOREMOVE) && !control(51,0),"Nonremoving peek entered SDK keyboard handler");drain();post(WM_KEYUP,VK_F4);drain();
        check(control(51,0)==1 && control(52,0)==1 && !control(57,0) && !control(58,0) && control(53,0)==Steinberg::KEY_F4,"Handled SDK key or paired release leaked to native child");
        control(50,0);post(WM_KEYDOWN,VK_F6);post(WM_KEYUP,VK_F6);drain();check(control(51,0)==1 && control(52,0)==1 && control(57,0)==1 && control(58,0)==1,"Unhandled SDK keyboard input did not fall back to native child");
        control(50,1);post(WM_KEYDOWN,VK_F4);drain();control(50,0);post(WM_KEYDOWN,VK_F4);post(WM_KEYUP,VK_F4);drain();check(control(51,0)==1 && control(52,0)==1 && !control(57,0) && !control(58,0),"Consumed key repeat/release lost pairing when SDK later refused it");
        {
            cw::PluginGraphInputGuard capture;
            check(cw::pluginGraphInputBlocked() && !cw::pluginEditorModalBlocked() && IsWindowEnabled(parent),
                  "Graph capture disabled the native window or started an SDK modal");
            control(50,4);post(WM_MOUSEWHEEL,MAKEWPARAM(0,30),0);drain();
            check(!control(55,0) && !control(60,0),"A captured editor accepted new wheel input");
        }
        check(!cw::pluginGraphInputBlocked(),"Graph capture leaked an editor input guard");
        control(50,4);post(WM_MOUSEWHEEL,MAKEWPARAM(0,30),0);drain();check(control(55,0)==1 && control(56,0)==250 && !control(60,0),"Fractional consumed wheel lost distance or leaked native input");
        control(50,0);post(WM_MOUSEWHEEL,MAKEWPARAM(0,short(-60)),0);drain();check(control(55,0)==1 && std::intptr_t(control(56,0))==-500 && control(60,0)==1,"Unconsumed fractional wheel did not fall back");
        control(50,0);post(WM_KEYDOWN,VK_PROCESSKEY);post(WM_KEYUP,VK_PROCESSKEY);post(WM_KEYDOWN,VK_PACKET);post(WM_KEYUP,VK_PACKET);post(WM_CHAR,0x4e2d);post(WM_IME_CHAR,0x6587);drain();check(!control(51,0) && !control(52,0) && control(57,0)==2 && control(58,0)==2 && control(59,0)>=1 && control(65,0)==1 && control(64,0)==0x6587,"IME/Unicode messages were intercepted by SDK shortcut translation");
        BYTE modifiedKeys[256]{};modifiedKeys[VK_CONTROL]=modifiedKeys[VK_SHIFT]=0x80;check(SetKeyboardState(modifiedKeys),"Cannot set test-local modifiers");control(50,1);post(WM_KEYDOWN,VK_RETURN,1|0x01000000);post(WM_KEYUP,VK_RETURN,1|0x01000000);drain();check(control(53,0)==Steinberg::KEY_ENTER && control(54,0)==(Steinberg::kShiftKey|Steinberg::kCommandKey),"SDK extended Enter/modifier mapping incorrect");check(SetKeyboardState(neutralKeys),"Cannot clear test-local modifiers");
        control(50,0);SendMessageW(parent,WM_ACTIVATE,WA_INACTIVE,0);SendMessageW(parent,WM_ACTIVATE,WA_ACTIVE,0);check(control(61,0)==1,"SDK activation did not gain focus");instrument->hideEditor();check(control(62,0)>=1,"Hiding editor did not notify SDK focus loss");check(instrument->showEditor(),"Input fixture failed reopening");
        control(50,7);{
            cw::ModalPluginWindows outer;cw::ModalPluginWindows inner;
            post(WM_KEYDOWN,VK_F4);post(WM_KEYUP,VK_F4);post(WM_CHAR,0x4e2d);post(WM_IME_CHAR,0x6587);post(WM_MOUSEWHEEL,MAKEWPARAM(0,120),0);drain();
            check(!control(51,0) && !control(52,0) && !control(55,0) && !control(57,0) && !control(58,0) && !control(59,0) && !control(65,0) && !control(60,0),"Queued modal input reached SDK or native child");
        }
        post(WM_KEYDOWN,VK_F4);post(WM_KEYUP,VK_F4);drain();check(control(51,0)==1 && control(52,0)==1 && !control(57,0) && !control(58,0),"SDK key routing did not resume after nested modal");
        struct PopupInput{unsigned messages=0,imeCleanup=0,pointer=0,pointerCleanup=0;WNDPROC original=nullptr;};std::array<PopupInput,3> popupInput{};
        std::array<HWND,4> popupWindows{};struct Popups{std::array<HWND,4> &windows;~Popups(){for(auto i=windows.rbegin();i!=windows.rend();++i)if(IsWindow(*i))DestroyWindow(*i);}}popups{popupWindows};
        auto createPopup=[&](HWND relation,PopupInput &state){
            const auto window=CreateWindowExW(WS_EX_TOOLWINDOW,L"EDIT",L"",WS_POPUP|WS_BORDER,20,20,200,80,relation,nullptr,GetModuleHandleW(nullptr),nullptr);check(window,"Cannot create SDK-owned popup fixture");
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&state));
            state.original=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(window,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(+[](HWND window,UINT message,WPARAM w,LPARAM l)->LRESULT{
                auto &state=*reinterpret_cast<PopupInput *>(GetWindowLongPtrW(window,GWLP_USERDATA));
                switch(message){
                case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP:
                case WM_NCPOINTERDOWN: case WM_NCPOINTERUPDATE: case WM_NCPOINTERUP:
                case WM_POINTERWHEEL: case WM_POINTERHWHEEL:
                    ++state.pointer;return 0;
                case WM_POINTERCAPTURECHANGED: case WM_POINTERLEAVE:
                    ++state.pointerCleanup;return 0;
                }
                if(message==WM_IME_STARTCOMPOSITION || message==WM_IME_COMPOSITION || message==WM_IME_ENDCOMPOSITION || message==WM_UNICHAR){
                    if(message==WM_IME_ENDCOMPOSITION || (message==WM_IME_COMPOSITION && (!l || l==CS_NOMOVECARET)))++state.imeCleanup;
                    else ++state.messages;
                    return 0;
                }
                if(message==WM_KEYDOWN || message==WM_KEYUP || message==WM_CHAR || message==WM_IME_CHAR || (message>=WM_MOUSEFIRST && message<=WM_MOUSELAST))++state.messages;
                return CallWindowProcW(state.original,window,message,w,l);
            })));
            ShowWindow(window,SW_SHOWNOACTIVATE);return window;
        };
        for(unsigned i=0;i<2;++i)popupWindows[i]=createPopup(i?popupWindows[0]:parent,popupInput[i]);
        popupWindows[2]=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"Unrelated app-owned tool",WS_OVERLAPPEDWINDOW,20,20,200,80,owner,nullptr,GetModuleHandleW(nullptr),nullptr);check(popupWindows[2],"Cannot create non-plugin tool fixture");
        auto popupMessage=[&](HWND window,UINT message,WPARAM w,LPARAM l=1){check(PostMessageW(window,message,w,l),"Cannot queue owned popup input");MSG event{};unsigned count=0;while(PeekMessageW(&event,window,0,0,PM_REMOVE)){check(++count<128,"Popup message loop did not converge");TranslateMessage(&event);DispatchMessageW(&event);}};
        control(50,7);popupMessage(popupWindows[0],WM_KEYDOWN,VK_F4);popupMessage(popupWindows[0],WM_KEYUP,VK_F4);popupMessage(popupWindows[0],WM_MOUSEWHEEL,MAKEWPARAM(0,30));popupMessage(popupWindows[0],WM_CHAR,'x');check(popupInput[0].messages && !control(51,0) && !control(52,0) && !control(55,0),"Popup native input did not bypass embedded SDK shortcut routing");popupInput[0].messages=0;
        constexpr std::array<UINT,8> pointerMessages{WM_POINTERDOWN,WM_POINTERUPDATE,WM_POINTERUP,
            WM_NCPOINTERDOWN,WM_NCPOINTERUPDATE,WM_NCPOINTERUP,WM_POINTERWHEEL,WM_POINTERHWHEEL};
        // The OS does not allow PostMessage to synthesize system pointer
        // messages. Convert a test marker before the real queue hooks run.
        auto dispatchPointer=[&](HWND window,UINT message){
            static thread_local UINT filtered = 0;
            static thread_local bool sawMarker = false;
            const auto bridge=SetWindowsHookExW(WH_GETMESSAGE,+[](int code,WPARAM removed,LPARAM data)->LRESULT{
                if(code==HC_ACTION && removed==PM_REMOVE && data){
                    auto &event=*reinterpret_cast<MSG *>(data);
                    if(event.message==WM_APP+52){
                        event.message=UINT(event.wParam);
                        event.wParam=1;
                        const auto result=CallNextHookEx(nullptr,code,removed,data);
                        filtered=event.message;
                        sawMarker=true;
                        return result;
                    }
                }
                return CallNextHookEx(nullptr,code,removed,data);
            },nullptr,GetCurrentThreadId());
            check(bridge,"Cannot install pointer fixture queue bridge");
            struct Unhook {HHOOK handle;~Unhook(){UnhookWindowsHookEx(handle);}} unhook{bridge};
            sawMarker=false;
            check(PostMessageW(window,WM_APP+52,message,0),"Cannot queue pointer fixture marker");
            MSG event{};
            while(!sawMarker && PeekMessageW(&event,window,0,0,PM_REMOVE)) {
                if(!sawMarker)DispatchMessageW(&event);
            }
            check(sawMarker && (filtered==WM_NULL || filtered==message),"Pointer fixture did not traverse the queue hooks");
            if(filtered==message)SendMessageW(window,message,1,0);
        };
        for(const auto message:pointerMessages)dispatchPointer(popupWindows[0],message);
        check(popupInput[0].pointer==pointerMessages.size(),"Pointer fixture did not reach existing popup");
        popupInput[0].pointer=0;
        SetActiveWindow(popupWindows[0]);SetFocus(popupWindows[0]);check(GetActiveWindow()==popupWindows[0] && GetFocus()==popupWindows[0],"Popup fixture cannot receive nonmodal activation/focus");
        {
            cw::ModalPluginWindows modal;
            check(!IsWindowEnabled(popupWindows[0]) && !IsWindowEnabled(popupWindows[1]) && IsWindowEnabled(popupWindows[2]),"Modal leaked plugin popup or disabled unrelated app tool");
            for(unsigned i=0;i<2;++i){popupMessage(popupWindows[i],WM_KEYDOWN,VK_F4);popupMessage(popupWindows[i],WM_KEYUP,VK_F4);popupMessage(popupWindows[i],WM_CHAR,'y');popupMessage(popupWindows[i],WM_IME_CHAR,0x6587);popupMessage(popupWindows[i],WM_MOUSEWHEEL,MAKEWPARAM(0,120));check(!popupInput[i].messages,"Queued modal input reached owned plugin popup");}
            popupMessage(popupWindows[0],WM_UNICHAR,0x1f3b9);
            popupMessage(popupWindows[0],WM_IME_STARTCOMPOSITION,0,0);
            popupMessage(popupWindows[0],WM_IME_COMPOSITION,0,GCS_COMPSTR|GCS_CURSORPOS);
            popupMessage(popupWindows[0],WM_IME_COMPOSITION,0,GCS_RESULTSTR);
            popupMessage(popupWindows[0],WM_IME_COMPOSITION,'x',CS_INSERTCHAR|CS_NOMOVECARET);
            popupMessage(popupWindows[0],WM_IME_COMPOSITION,0,0);
            popupMessage(popupWindows[0],WM_IME_COMPOSITION,0,CS_NOMOVECARET);
            popupMessage(popupWindows[0],WM_IME_ENDCOMPOSITION,0,0);
            check(!popupInput[0].messages && popupInput[0].imeCleanup==3,
                  "Modal leaked IME composition or swallowed cleanup");
            // A popup created after the modal snapshot is still enabled. It
            // must not activate, focus or consume queued input during modal UI.
            popupWindows[3]=createPopup(parent,popupInput[2]);check(IsWindowEnabled(popupWindows[3]),"Late popup fixture was unexpectedly disabled at creation");
            SetActiveWindow(popupWindows[3]);SetFocus(popupWindows[3]);check(GetActiveWindow()!=popupWindows[3] && GetFocus()!=popupWindows[3],"New plugin popup stole activation/focus during modal");
            popupMessage(popupWindows[3],WM_LBUTTONDOWN,MK_LBUTTON);popupMessage(popupWindows[3],WM_LBUTTONUP,0);popupMessage(popupWindows[3],WM_RBUTTONDOWN,MK_RBUTTON);popupMessage(popupWindows[3],WM_MOUSEHWHEEL,MAKEWPARAM(0,30));popupMessage(popupWindows[3],WM_CHAR,'q');check(!popupInput[2].messages,"New modal popup consumed queued pointer/text input");
            popupMessage(popupWindows[3],WM_IME_STARTCOMPOSITION,0,0);
            popupMessage(popupWindows[3],WM_IME_COMPOSITION,0,GCS_COMPSTR);
            check(!popupInput[2].messages,"New modal popup consumed queued IME preedit");
            for(const auto message:pointerMessages){
                dispatchPointer(popupWindows[0],message);
                dispatchPointer(popupWindows[3],message);
            }
            check(!popupInput[0].pointer,"Modal leaked queued pointer input to an existing popup");
            dispatchPointer(popupWindows[3],WM_POINTERLEAVE);
            dispatchPointer(popupWindows[3],WM_POINTERCAPTURECHANGED);
            check(!popupInput[2].pointer && popupInput[2].pointerCleanup==2,
                  "Modal leaked queued pointer input or swallowed gesture cleanup");
        }
        for(const auto message:pointerMessages)dispatchPointer(popupWindows[3],message);
        check(popupInput[2].pointer==pointerMessages.size(),"Closing modal did not restore native pointer input");
        check(IsWindowEnabled(popupWindows[0]) && IsWindowEnabled(popupWindows[1]) && IsWindowEnabled(popupWindows[2]),"Modal did not restore popup enable states");
        popupMessage(popupWindows[0],WM_UNICHAR,0x1f3b9);
        popupMessage(popupWindows[0],WM_IME_STARTCOMPOSITION,0,0);
        popupMessage(popupWindows[0],WM_IME_COMPOSITION,0,GCS_COMPSTR);
        popupMessage(popupWindows[0],WM_IME_COMPOSITION,0,GCS_RESULTSTR);
        check(popupInput[0].messages==4 && !control(51,0),"Popup Unicode and IME composition did not resume after modal");
        SetActiveWindow(popupWindows[3]);SetFocus(popupWindows[3]);check(GetActiveWindow()==popupWindows[3] && GetFocus()==popupWindows[3],"Late popup activation/focus did not resume after modal");popupMessage(popupWindows[3],WM_LBUTTONUP,0);check(popupInput[2].messages,"Late popup mouse input did not resume after modal");
        for(bool createdDuringModal:{false,true}){
            std::unique_ptr<cw::ModalPluginWindows> creationModal;
            if(createdDuringModal)creationModal=std::make_unique<cw::ModalPluginWindows>();
            struct Secondary {
                std::atomic<HWND> first{nullptr},late{nullptr},unrelated{nullptr};
                std::atomic<unsigned> messages{0},ack{0};
                std::atomic<bool> done{false},focused{false};
                DWORD thread=0;
                std::exception_ptr error;
            } secondary;
            std::thread guiThread([&]{
                std::vector<HWND> windows;
                try{
                    WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"CentweaveSecondaryGuiTest";
                    cls.lpfnWndProc=[](HWND w,UINT m,WPARAM wp,LPARAM lp)->LRESULT{
                        if(m==WM_NCCREATE)SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
                        auto *state=reinterpret_cast<Secondary*>(GetWindowLongPtrW(w,GWLP_USERDATA));
                        if(state && (m==WM_UNICHAR || m==WM_IME_STARTCOMPOSITION || m==WM_IME_COMPOSITION)){
                            ++state->messages;
                            return 0;
                        }
                        if(state && (m==WM_CHAR || m==WM_KEYDOWN || m==WM_LBUTTONDOWN))++state->messages;
                        return DefWindowProcW(w,m,wp,lp);
                    };
                    RegisterClassW(&cls);
                    auto create=[&](bool unrelated=false){
                        auto w=CreateWindowExW(WS_EX_TOOLWINDOW,cls.lpszClassName,L"Secondary GUI input",WS_POPUP|WS_BORDER,10,10,160,80,unrelated?nullptr:parent,nullptr,cls.hInstance,&secondary);
                        if(!w)throw std::runtime_error("Cannot create secondary GUI popup");
                        windows.push_back(w);ShowWindow(w,SW_SHOWNOACTIVATE);return w;
                    };
                    secondary.thread=GetCurrentThreadId();secondary.first.store(create(),std::memory_order_release);
                    MSG m{};
                    while(GetMessageW(&m,nullptr,0,0)>0){
                        if(!m.hwnd && m.message==WM_APP+51){
                            if(m.wParam==1)secondary.late.store(create(),std::memory_order_release);
                            if(m.wParam==3)secondary.unrelated.store(create(true),std::memory_order_release);
                            if(m.wParam==2){auto w=secondary.late.load();if(!w)w=secondary.first.load();SetActiveWindow(w);SetFocus(w);secondary.focused=GetFocus()==w;}
                            ++secondary.ack;
                        }else {TranslateMessage(&m);DispatchMessageW(&m);}
                    }
                }catch(...){secondary.error=std::current_exception();}
                for(auto i=windows.rbegin();i!=windows.rend();++i)DestroyWindow(*i);
                secondary.done.store(true,std::memory_order_release);
            });
            auto pumpSecondary=[&](auto finished){
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(!finished() && !secondary.done.load(std::memory_order_acquire)){
                    MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
                    check(std::chrono::steady_clock::now()<deadline,"Secondary GUI request timed out");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if(secondary.done.load(std::memory_order_acquire) && secondary.error)std::rethrow_exception(secondary.error);
            };
            struct FinishSecondary {
                Secondary &state;std::thread &thread;
                ~FinishSecondary(){
                    if(state.thread)PostThreadMessageW(state.thread,WM_QUIT,0,0);
                    while(!state.done.load(std::memory_order_acquire)){
                        MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    thread.join();
                }
            } finishSecondary{secondary,guiThread};
            pumpSecondary([&]{return secondary.first.load(std::memory_order_acquire)!=nullptr;});
            auto command=[&](unsigned value){
                const auto next=secondary.ack.load()+1;
                check(PostThreadMessageW(secondary.thread,WM_APP+51,value,0),"Cannot post secondary GUI command");
                pumpSecondary([&]{return secondary.ack.load()>=next;});
            };
            auto input=[&](HWND w){
                check(PostMessageW(w,WM_CHAR,'q',1) && PostMessageW(w,WM_KEYDOWN,VK_F4,1) &&
                      PostMessageW(w,WM_LBUTTONDOWN,MK_LBUTTON,0) && PostMessageW(w,WM_UNICHAR,0x1f3b9,0) &&
                      PostMessageW(w,WM_IME_STARTCOMPOSITION,0,0) && PostMessageW(w,WM_IME_COMPOSITION,0,GCS_COMPSTR) &&
                      PostMessageW(w,WM_IME_COMPOSITION,0,GCS_RESULTSTR),"Cannot queue secondary GUI input");
                command(0);
            };
            if(createdDuringModal){
                command(2);check(!secondary.focused,"A wholly new plugin GUI thread stole modal focus");
                input(secondary.first);check(!secondary.messages,"A wholly new plugin GUI thread consumed modal input");
                command(1);command(2);check(!secondary.focused,"New thread's second popup stole modal focus");
                input(secondary.late);check(!secondary.messages,"New thread's second popup consumed modal input");
                command(3);input(secondary.unrelated);check(secondary.messages>0,"New-thread guard blocked an unrelated window");
                secondary.messages=0;creationModal.reset();
            }
            command(2);check(secondary.focused,"Secondary GUI baseline cannot obtain focus");
            input(secondary.first);check(secondary.messages>0,"Secondary GUI baseline did not receive input");
            secondary.messages=0;
            {
                cw::ModalPluginWindows modal;
                input(secondary.first);check(!secondary.messages,"Modal input reached an existing secondary GUI popup");
                {
                    cw::ModalPluginWindows inner;
                    input(secondary.first);check(!secondary.messages,"Nested modal leaked secondary GUI input");
                }
                input(secondary.first);check(!secondary.messages,"Closing inner modal removed outer secondary GUI protection");
                check(!SendMessageW(parent,cw::pluginModalServiceMessage,1,0),"Modal observer accepted an invalid owner");
                check(!SendMessageW(parent,cw::pluginModalServiceMessage,2,reinterpret_cast<LPARAM>(owner)),"Modal observer accepted an invalid operation");
                check(SendMessageW(parent,cw::pluginModalServiceMessage,1,reinterpret_cast<LPARAM>(owner))==1,"Local-process observation did not attach");
                const auto serviceToken=GetPropW(parent,cw::pluginModalServiceProperty);
                check(serviceToken && SendMessageW(parent,cw::pluginModalServiceMessage,1,reinterpret_cast<LPARAM>(owner))==1,
                      "Nested observation lost the service token");
                command(1);command(2);check(!secondary.focused,"Late secondary GUI popup stole modal focus");
                input(secondary.late);check(!secondary.messages,"Modal input reached a late secondary GUI popup");
                check(SendMessageW(parent,cw::pluginModalServiceMessage,0,reinterpret_cast<LPARAM>(owner))==1 &&
                      GetPropW(parent,cw::pluginModalServiceProperty)==serviceToken,"Inner observation prematurely released the outer observer");
                input(secondary.first);check(!secondary.messages,"Inner observation release leaked modal input");
                check(SendMessageW(parent,cw::pluginModalServiceMessage,0,reinterpret_cast<LPARAM>(owner))==1 &&
                      !GetPropW(parent,cw::pluginModalServiceProperty) && !IsWindowEnabled(parent),
                      "Observation release changed the host-owned modal state");
            }
            command(2);check(secondary.focused,"Secondary GUI focus did not resume after modal");
            input(secondary.late);check(secondary.messages>0,"Secondary GUI input did not resume after modal");
            // Emulate a missing IPC release after the host leaves modal state.
            // The worker timer must recover without enabling pre-disabled UI.
            EnableWindow(secondary.first,FALSE);
            check(SetPropW(owner,cw::pluginModalDepthProperty,reinterpret_cast<HANDLE>(1)),"Cannot establish lost-release fixture");
            struct RemoveFixtureDepth {HWND owner;~RemoveFixtureDepth(){RemovePropW(owner,cw::pluginModalDepthProperty);}} removeFixtureDepth{owner};
            check(SendMessageW(parent,cw::pluginModalServiceMessage,1,reinterpret_cast<LPARAM>(owner))==1,
                  "Lost-release observer did not attach");
            const auto lostToken=GetPropW(parent,cw::pluginModalServiceProperty);
            check(lostToken && !IsWindowEnabled(parent) && !IsWindowEnabled(secondary.late),"Observer did not disable its captured windows");
            const auto stillModal=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
            pumpSecondary([&]{return std::chrono::steady_clock::now()>=stillModal;});
            check(GetPropW(parent,cw::pluginModalServiceProperty)==lostToken && !IsWindowEnabled(parent),
                  "Recovery timer released a live modal observer");
            RemovePropW(owner,cw::pluginModalDepthProperty);
            pumpSecondary([&]{return !GetPropW(parent,cw::pluginModalServiceProperty);});
            check(IsWindowEnabled(parent) && IsWindowEnabled(secondary.late) && !IsWindowEnabled(secondary.first),
                  "Lost-release recovery did not preserve original enable states");
            check(SendMessageW(parent,cw::pluginModalServiceMessage,0,reinterpret_cast<LPARAM>(owner))==1,
                  "Delayed release was not idempotent after automatic recovery");
            EnableWindow(secondary.first,TRUE);
            command(2);check(secondary.focused,"Focus did not resume after lost-release recovery");
            secondary.messages=0;input(secondary.late);check(secondary.messages>0,"Input did not resume after lost-release recovery");
            std::cout<<"PASS plugin GUI thread created "<<(createdDuringModal?"after":"before")<<" modal scope: popup input/focus, unrelated-window input, nested observation and lost-release recovery\n";
        }
        instrument.reset();check(!visibleParents() && control(1,0)==control(2,0) && !control(5,0),"Input tests leaked SDK editor/frame resources");
        std::cout<<"PASS native SDK input: consumed/fallback/repeat keys, modifiers, fractional wheels, IME bypass, focus and nested modal queue isolation\n";
    }
    cw::NativeEditor native;auto first=native.create(320,180,false);
    int width=0,height=0;
    check(first && native.create(401,211,false)==first && native.clientSize(width,height) && width==401 && height==211,
          "Reused native parent ignored the retry editor dimensions");
    check(SetWindowPos(first,nullptr,-30000,-30000,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE),
          "Cannot move editor to a removed-screen test position");
    check(DestroyWindow(first),"Native lifetime fixture failed");
    check(!native.clientSize(width,height) && !native.resizeClient(400,200),"Destroyed native editor accepted resizing");
    auto second=native.create(517,293,false);
    check(second && IsWindow(second) && native.clientSize(width,height) && width==517 && height==293 && !IsWindowVisible(second),"Native editor could not be recreated with new dimensions");
    RECT recreated{};MONITORINFO recoveredMonitor{};recoveredMonitor.cbSize=sizeof(recoveredMonitor);
    check(GetWindowRect(second,&recreated) &&
          GetMonitorInfoW(MonitorFromWindow(second,MONITOR_DEFAULTTONEAREST),&recoveredMonitor) &&
          recreated.left>=recoveredMonitor.rcWork.left && recreated.top>=recoveredMonitor.rcWork.top,
          "Restoring a removed-screen position stranded the new parent");
    // Device/work-area changes must recover a parent left on a removed screen
    // without requiring a hide/reopen or altering its client viewport.
    for(const auto message:{WM_DISPLAYCHANGE,WM_SETTINGCHANGE}){
        check(SetWindowPos(second,nullptr,-30000,-30000,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE),"Cannot position test editor outside work area");
        RECT before{};check(GetWindowRect(second,&before),"Cannot read displaced editor");
        MONITORINFO monitor{};monitor.cbSize=sizeof(monitor);
        check(GetMonitorInfoW(MonitorFromWindow(second,MONITOR_DEFAULTTONEAREST),&monitor),"Cannot query editor recovery work area");
        check(before.right<monitor.rcWork.left || before.bottom<monitor.rcWork.top,"Offscreen fixture was already recovered by the OS");
        const auto active=GetActiveWindow();
        SendMessageW(second,message,message==WM_SETTINGCHANGE?SPI_SETWORKAREA:32,0);
        RECT after{};check(GetWindowRect(second,&after),"Cannot read recovered editor");
        check(after.left>=monitor.rcWork.left && after.top>=monitor.rcWork.top && after.right<=monitor.rcWork.right && after.bottom<=monitor.rcWork.bottom,
              "Display/work-area change left plugin parent unreachable");
        check(native.clientSize(width,height) && width==517 && height==293 && !IsWindowVisible(second) && GetActiveWindow()==active,
              "Display recovery resized, showed or activated the hidden editor");
    }
    {
        struct DpiTrace {
            HWND window;
            WNDPROC original=nullptr;
            unsigned moves=0,sizes=0;
            bool nest=false;
            std::array<float,4> scales{};
            unsigned scaleCount=0;
            static LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM w,LPARAM l){
                auto &self=*static_cast<DpiTrace *>(GetPropW(window,L"CentweaveDpiTrace"));
                if(message==WM_WINDOWPOSCHANGING)++self.moves;
                const auto result=CallWindowProcW(self.original,window,message,w,l);
                if(message==WM_WINDOWPOSCHANGED && self.nest &&
                   !(reinterpret_cast<const WINDOWPOS *>(l)->flags&SWP_NOMOVE)){
                    self.nest=false;
                    SendMessageW(window,WM_DPICHANGED,MAKELONG(192,192),0);
                }
                return result;
            }
            ~DpiTrace(){
                if(original)SetWindowLongPtrW(window,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(original));
                RemovePropW(window,L"CentweaveDpiTrace");
            }
        } trace{second};
        check(SetPropW(second,L"CentweaveDpiTrace",&trace),"Cannot attach DPI trace");
        trace.original=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(second,GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(&DpiTrace::procedure)));
        check(trace.original!=nullptr,"Cannot subclass DPI fixture");
        native.context=&trace;
        native.resized=[](void *context,int,int){++static_cast<DpiTrace *>(context)->sizes;};
        native.scaleChanged=[](void *context,float scale){
            auto &state=*static_cast<DpiTrace *>(context);
            if(state.scaleCount<state.scales.size())state.scales[state.scaleCount]=scale;
            ++state.scaleCount;
        };
        RECT bounds{};check(GetWindowRect(second,&bounds),"Cannot query DPI fixture bounds");
        auto suggested=bounds;suggested.left+=11;suggested.top+=13;
        suggested.right+=100;suggested.bottom+=100; // The SDK controls client size.
        const auto active=GetActiveWindow();
        SendMessageW(second,WM_DPICHANGED,MAKELONG(144,144),reinterpret_cast<LPARAM>(&suggested));
        check(GetWindowRect(second,&bounds) && bounds.left==suggested.left && bounds.top==suggested.top &&
              trace.moves==1 && trace.sizes==0 && trace.scaleCount==1 && trace.scales[0]==1.5f &&
              native.clientSize(width,height) && width==517 && height==293 &&
              !IsWindowVisible(second) && GetActiveWindow()==active,
              "DPI move/size transaction changed client, focus or visibility");
        trace.nest=true;trace.scaleCount=0;suggested.left+=9;suggested.top+=8;
        SendMessageW(second,WM_DPICHANGED,MAKELONG(168,168),reinterpret_cast<LPARAM>(&suggested));
        check(!trace.nest && trace.scaleCount==1 && trace.scales[0]==2.f && trace.sizes==0,
              "Older DPI notification overrode the nested monitor scale");

        MONITORINFO monitor{};monitor.cbSize=sizeof(monitor);
        check(GetMonitorInfoW(MonitorFromWindow(second,MONITOR_DEFAULTTONEAREST),&monitor),
              "Cannot query the DPI fixture work area");
        check(GetWindowRect(second,&bounds),"Cannot query the editor before moving it near an edge");
        auto edge=bounds;
        OffsetRect(&edge,monitor.rcWork.right-185-edge.left,monitor.rcWork.top+62-edge.top);
        trace.moves=trace.scaleCount=0;
        SendMessageW(second,WM_DPICHANGED,MAKELONG(144,144),reinterpret_cast<LPARAM>(&edge));
        check(GetWindowRect(second,&bounds) && bounds.left==edge.left && bounds.top==edge.top &&
              trace.moves==1 && trace.scaleCount==1 && trace.scales[0]==1.5f &&
              native.clientSize(width,height) && width==517 && height==293 && GetActiveWindow()==active,
              "DPI placement snapped a reachable editor away from the suggested position");
        check(native.resizeClient(541,317) && GetWindowRect(second,&bounds) && bounds.left==edge.left &&
              bounds.top==edge.top && native.clientSize(width,height) && width==541 && height==317,
              "A subsequent SDK resize lost the reachable DPI placement");

        for(const UINT dpi:{144u,192u,96u}){
            const auto margins=cw::NativeEditorChrome::frameInsets(dpi,second);
            SIZE requested{1,1};
            trace.moves=trace.scaleCount=0;
            check(SendMessageW(second,WM_GETDPISCALEDSIZE,dpi,reinterpret_cast<LPARAM>(&requested))==TRUE &&
                  requested.cx==width+margins.left+margins.right && requested.cy==height+margins.top+margins.bottom &&
                  trace.moves==0 && trace.scaleCount==0,
                  "DPI size negotiation did not preserve the SDK client dimensions");
        }
        native.context=nullptr;native.resized=nullptr;native.scaleChanged=nullptr;
        std::cout<<"PASS native DPI transaction: SDK size and reachable edge placement, focus, nested scale, and 144/192/96 DPI negotiation\n";
    }
    // The Windows taskbar and system menu can restore a window without
    // calling NativeEditor::show().
    for(const auto message:{WM_DISPLAYCHANGE,WM_SETTINGCHANGE}){
        check(SetWindowPos(second,nullptr,-30000,-30000,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE),
              "Cannot place the minimized editor on the removed-screen fixture");
        ShowWindow(second,SW_SHOWNA);
        ShowWindow(second,SW_SHOWMINNOACTIVE);
        check(IsIconic(second),"Cannot minimize the removed-screen fixture");
        const auto active=GetActiveWindow();
        SendMessageW(second,message,message==WM_SETTINGCHANGE?SPI_SETWORKAREA:32,0);
        check(IsIconic(second) && GetActiveWindow()==active,"Display change restored or activated a minimized editor");
        ShowWindow(second,SW_SHOWNOACTIVATE);
        RECT restored{};MONITORINFO monitor{};monitor.cbSize=sizeof(monitor);
        check(!IsIconic(second) && GetWindowRect(second,&restored) &&
              GetMonitorInfoW(MonitorFromWindow(second,MONITOR_DEFAULTTONEAREST),&monitor),
              "Windows could not restore the removed-screen fixture");
        check(restored.left>=monitor.rcWork.left && restored.top>=monitor.rcWork.top &&
              restored.right<=monitor.rcWork.right && restored.bottom<=monitor.rcWork.bottom,
              "Native restore left the editor on its removed screen");
        check(native.clientSize(width,height) && width==541 && height==317 && GetActiveWindow()==active,
              "Native restore changed the client size or activated the editor");
        native.hide();
    }
    // A scale-aware editor may request a new viewport while minimized.
    // Restoring with the old rectangle desynchronizes the plugin and parent.
    check(SetWindowPos(second,nullptr,100,100,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE),
          "Cannot position the window for the minimized DPI fixture");
    check(native.show(),"Cannot show the minimized DPI fixture");
    ShowWindow(second,SW_MINIMIZE);
    check(IsIconic(second) && native.clientSize(width,height) && width==541 && height==317,
          "Minimized editor no longer reports its accepted SDK viewport");
    struct MinimizedDpi {
        cw::NativeEditor *editor;
        bool resized=false;
        float scale=0;
        int width=607,height=359;
        unsigned resizeNotifications=0;
    } minimized{&native};
    native.context=&minimized;
    native.resized=[](void *context,int,int){++static_cast<MinimizedDpi *>(context)->resizeNotifications;};
    native.scaleChanged=[](void *context,float scale){
        auto &state=*static_cast<MinimizedDpi *>(context);
        state.scale=scale;
        state.resized=state.editor->resizeClient(state.width,state.height);
    };
    SendMessageW(second,WM_DPICHANGED,MAKELONG(144,144),0);
    check(minimized.scale==1.5f && minimized.resized && IsIconic(second) &&
          native.clientSize(width,height) && width==607 && height==359,
          "A DPI-driven SDK resize changed the minimized state or discarded the pending viewport");
    SendMessageW(second,WM_SIZE,SIZE_MAXHIDE,0);
    SendMessageW(second,WM_SIZE,SIZE_MAXSHOW,0);
    check(IsIconic(second) && native.clientSize(width,height) && width==607 && height==359,
          "An unrelated popup notification discarded the postponed SDK viewport");
    check(native.show() && !IsIconic(second) && native.clientSize(width,height) && width==607 && height==359,
          "Restoring the editor lost the viewport agreed while it was minimized");
    ShowWindow(second,SW_MAXIMIZE);
    int maximizedWidth=0,maximizedHeight=0;
    check(IsZoomed(second) && native.clientSize(maximizedWidth,maximizedHeight) &&
          (maximizedWidth!=607 || maximizedHeight!=359),"Native editor did not acquire the maximized viewport");
    ShowWindow(second,SW_MINIMIZE);
    check(IsIconic(second) && native.clientSize(width,height) && width==maximizedWidth && height==maximizedHeight,
          "The minimized editor lost the maximized viewport needed for SDK resize rollback");
    ShowWindow(second,SW_RESTORE);
    check(IsZoomed(second),"A normal restore without a pending viewport did not return to maximized");
    ShowWindow(second,SW_MINIMIZE);
    minimized.resized=false;
    minimized.width=691;minimized.height=387;
    SendMessageW(second,WM_DPICHANGED,MAKELONG(192,192),0);
    check(IsIconic(second) && minimized.scale==2.f && minimized.resized &&
          native.clientSize(width,height) && width==691 && height==387,
          "A viewport request while minimized from maximized was not accepted");
    const auto prior=minimized.resizeNotifications;
    check(native.show() && !IsIconic(second) && !IsZoomed(second) &&
          native.clientSize(width,height) && width==691 && height==387 && minimized.resizeNotifications==prior,
          "Restoring a previously maximized editor discarded its pending SDK viewport");
    native.context=nullptr;native.scaleChanged=nullptr;native.resized=nullptr;
    ShowWindow(second,SW_MAXIMIZE);
    check(IsZoomed(second),"Cannot maximize the automatic viewport correction fixture");
    {
        struct RestoreTrace {
            HWND window;
            WNDPROC original=nullptr;
            unsigned positioning=0,activationAllowed=0;
            static LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM w,LPARAM l){
                auto &trace=*static_cast<RestoreTrace *>(GetPropW(window,L"CentweaveViewportRestoreTrace"));
                if(message==WM_WINDOWPOSCHANGING){
                    ++trace.positioning;
                    if(!(reinterpret_cast<const WINDOWPOS *>(l)->flags&SWP_NOACTIVATE))++trace.activationAllowed;
                }
                return CallWindowProcW(trace.original,window,message,w,l);
            }
            ~RestoreTrace(){
                if(original)SetWindowLongPtrW(window,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(original));
                RemovePropW(window,L"CentweaveViewportRestoreTrace");
            }
        } trace{second};
        check(SetPropW(second,L"CentweaveViewportRestoreTrace",&trace),"Cannot attach viewport correction trace");
        trace.original=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(second,GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(&RestoreTrace::procedure)));
        check(trace.original!=nullptr,"Cannot subclass viewport correction fixture");
        const auto active=GetActiveWindow(),focus=GetFocus();
        check(native.restoreClientSize(541,317) && !IsIconic(second) && !IsZoomed(second) &&
              native.clientSize(width,height) && width==541 && height==317,
              "Automatic viewport correction did not restore the maximized parent's client size");
        check(trace.positioning>=2 && !trace.activationAllowed && GetActiveWindow()==active && GetFocus()==focus,
              "Automatic viewport correction allowed window activation");
    }
    native.hide();
    std::cout<<"PASS minimized editor restores the DPI-driven SDK viewport from normal and maximized states\n";
    std::cout<<"PASS "<<(clap?"CLAP":"VST3")<<" SDK creation/attachment failures, retry, hidden transaction, hide/reopen, native-parent placement recovery and balanced GUI resources\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
