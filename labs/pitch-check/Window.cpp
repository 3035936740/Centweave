// SPDX-License-Identifier: MIT
#include "Pitch.h"
#include "Ids.h"
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <future>
#include <string>

#pragma comment(linker,"/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
std::wstring wide(const char *text) {
    int n=MultiByteToWideChar(CP_UTF8,0,text,-1,nullptr,0);
    if(!n)return L"检测失败";
    std::wstring result(n,L'\0');
    MultiByteToWideChar(CP_UTF8,0,text,-1,result.data(),n);
    result.pop_back();
    return result;
}
std::wstring field(HWND window,int id) {
    std::wstring value(GetWindowTextLengthW(GetDlgItem(window,id))+1,L'\0');
    value.resize(GetDlgItemTextW(window,id,value.data(),int(value.size())));
    return value;
}
double number(HWND window,int id) {
    auto value=field(window,id);
    wchar_t *end=nullptr;
    double parsed=std::wcstod(value.c_str(),&end);
    if(end==value.c_str() || *end || !std::isfinite(parsed))throw std::runtime_error("请输入有效数字。");
    return parsed;
}
void choose(HWND window) {
    wchar_t path[32768]{};
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner=window;
    dialog.lpstrFilter=L"音频文件 (*.wav;*.flac;*.mp3)\0*.wav;*.flac;*.mp3\0所有文件\0*.*\0";
    dialog.lpstrFile=path;
    dialog.nMaxFile=std::size(path);
    dialog.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR;
    if(GetOpenFileNameW(&dialog))SetDlgItemTextW(window,ID_FILE,path);
}
double displayCents(double value) {
    return std::abs(value)<.0005?0.:value;
}
void plot(const DRAWITEMSTRUCT &item,const pitch::Report &report) {
    auto dc=item.hDC;
    const int w=item.rcItem.right,h=item.rcItem.bottom;
    const auto pen=SelectObject(dc,GetStockObject(DC_PEN));
    const auto brush=SelectObject(dc,GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc,RGB(20,31,40));
    FillRect(dc,&item.rcItem,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    for(int i=1;i<8;++i) {
        SetDCPenColor(dc,i==4?RGB(138,160,172):RGB(39,54,66));
        MoveToEx(dc,0,h*i/8,nullptr);LineTo(dc,w,h*i/8);
    }
    const double scale=std::max({1.,-report.low,report.high});
    wchar_t label[48];
    swprintf_s(label,L"±%.2f ¢",scale);
    SetBkMode(dc,TRANSPARENT);
    SetTextColor(dc,RGB(200,220,237));
    if(report.valid)TextOutW(dc,5,3,label,int(wcslen(label)));
    SetDCPenColor(dc,RGB(95,227,197));
    SetDCBrushColor(dc,RGB(95,227,197));
    bool prior=false;
    for(std::size_t i=0;i<report.frames.size();++i) {
        auto hz=report.frames[i].hz;
        if(!hz){prior=false;continue;}
        int x=report.frames.size()==1?w/2:8+int(i*(w-16)/(report.frames.size()-1));
        int y=h/2-int(std::round(report.cents(*hz)/scale*(h/2-8)));
        if(prior)LineTo(dc,x,y);
        Ellipse(dc,x-3,y-3,x+4,y+4);
        MoveToEx(dc,x,y,nullptr);
        prior=true;
    }
    SelectObject(dc,brush);
    SelectObject(dc,pen);
}
struct Window {
    std::future<pitch::Report> work;
    std::stop_source stop;
    pitch::Report result;
    bool closing=false;
    void reset(HWND window) {
        result={};
        ListView_DeleteAllItems(GetDlgItem(window,ID_TABLE));
        SetDlgItemTextW(window,ID_SUMMARY,L"");
        SetDlgItemTextW(window,ID_STATUS,L"选择 WAV、FLAC 或 MP3 文件，或直接拖入窗口。检测时长 0.16–30 秒。");
        InvalidateRect(GetDlgItem(window,ID_PLOT),nullptr,FALSE);
    }
    void display(HWND window) {
        wchar_t line[256];
        const auto &r=result;
        swprintf_s(line,L"目标 %.4f Hz     实测中位数 %.4f Hz     偏差 %+.3f ¢     %u Hz",
                   r.target,r.target*std::exp2(r.median/1200),displayCents(r.median),r.rate);
        SetDlgItemTextW(window,ID_STATUS,line);
        swprintf_s(line,L"RMS %.3f ¢      最低 %+.3f ¢      最高 %+.3f ¢      有效帧 %zu / %zu %s",
                   r.rms,displayCents(r.low),displayCents(r.high),r.valid,r.frames.size(),r.valid*4<r.frames.size()*3?L"（样本不足）":L"");
        SetDlgItemTextW(window,ID_SUMMARY,line);
        InvalidateRect(GetDlgItem(window,ID_PLOT),nullptr,FALSE);
        auto table=GetDlgItem(window,ID_TABLE);
        int i=0;
        for(auto &frame:r.frames) {
            LVITEMW row{};
            row.mask=LVIF_TEXT;
            row.iItem=i;
            swprintf_s(line,L"%.4f",frame.time);
            row.pszText=line;
            ListView_InsertItem(table,&row);
            if(frame.hz)swprintf_s(line,L"%.4f",*frame.hz);
            else wcscpy_s(line,L"未识别");
            ListView_SetItemText(table,i,1,line);
            if(frame.hz)swprintf_s(line,L"%+.3f",displayCents(r.cents(*frame.hz)));
            else wcscpy_s(line,L"—");
            ListView_SetItemText(table,i,2,line);
            ++i;
        }
    }
    void busy(HWND window,bool active) {
        for(int i=ID_FILE;i<=ID_CHANNEL;++i)EnableWindow(GetDlgItem(window,i),!active);
        SetDlgItemTextW(window,ID_RUN,active?L"取消":L"检测选段");
    }
    void begin(HWND window) {
        if(work.valid()){
            stop.request_stop();
            SetDlgItemTextW(window,ID_STATUS,L"正在取消…");
            return;
        }
        reset(window);
        pitch::Request request;
        request.file=field(window,ID_FILE);
        if(request.file.empty()){choose(window);request.file=field(window,ID_FILE);}
        if(request.file.empty())return;
        request.hz=number(window,ID_HZ);
        request.offset=number(window,ID_OFFSET);
        request.start=number(window,ID_START);
        request.duration=number(window,ID_DURATION);
        request.channel=pitch::Channel(SendDlgItemMessageW(window,ID_CHANNEL,CB_GETCURSEL,0,0));
        stop=std::stop_source{};
        if(!SetTimer(window,1,40,nullptr))throw std::runtime_error("无法启动检测。");
        work=std::async(std::launch::async,pitch::analyze,request,stop.get_token());
        busy(window,true);
        SetDlgItemTextW(window,ID_STATUS,L"正在分析选段…");
    }
    void poll(HWND window) {
        if(!work.valid() || work.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
        KillTimer(window,1);
        busy(window,false);
        if(closing){EndDialog(window,0);return;}
        result=work.get();
        if(stop.stop_requested()){reset(window);return;}
        display(window);
    }
};
INT_PTR CALLBACK dialogProc(HWND window,UINT message,WPARAM w,LPARAM l) {
    auto *app=reinterpret_cast<Window *>(GetWindowLongPtrW(window,DWLP_USER));
    if(message==WM_INITDIALOG) {
        app=reinterpret_cast<Window *>(l);
        SetWindowLongPtrW(window,DWLP_USER,l);
        auto table=GetDlgItem(window,ID_TABLE);
        ListView_SetExtendedListViewStyle(table,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER);
        RECT rect{};
        GetClientRect(table,&rect);
        int col=0;
        for(auto title:{L"中心时间 (s)",L"实测频率 (Hz)",L"偏差 (¢)"}) {
            LVCOLUMNW spec{};
            spec.mask=LVCF_TEXT|LVCF_WIDTH;
            spec.pszText=const_cast<wchar_t *>(title);
            spec.cx=(rect.right-GetSystemMetrics(SM_CXVSCROLL)-3)/3;
            ListView_InsertColumn(table,col,&spec);
            ++col;
        }
        for(auto name:{L"左 / 单声道",L"右",L"左右混合"})
            SendDlgItemMessageW(window,ID_CHANNEL,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(name));
        SendDlgItemMessageW(window,ID_CHANNEL,CB_SETCURSEL,0,0);
        SetDlgItemTextW(window,ID_HZ,L"440");
        SetDlgItemTextW(window,ID_OFFSET,L"0");
        SetDlgItemTextW(window,ID_START,L"0");
        SetDlgItemTextW(window,ID_DURATION,L"1");
        DragAcceptFiles(window,TRUE);
        app->reset(window);
        return TRUE;
    }
    if(!app)return FALSE;
    try {
        if(message==WM_CLOSE || (message==WM_COMMAND && LOWORD(w)==IDCANCEL)){
            if(app->work.valid()){
                app->closing=true;
                app->stop.request_stop();
                SetDlgItemTextW(window,ID_STATUS,L"正在结束检测…");
            }else EndDialog(window,0);
            return TRUE;
        }
        if(message==WM_COMMAND){
            const auto id=LOWORD(w),code=HIWORD(w);
            if(id==ID_OPEN && code==BN_CLICKED)choose(window);
            else if((id==ID_RUN || id==IDOK) && code==BN_CLICKED)app->begin(window);
            else if((id==ID_CHANNEL && code==CBN_SELCHANGE) || (id>=ID_FILE && id<=ID_DURATION && code==EN_CHANGE))
                app->reset(window);
            else return FALSE;
            return TRUE;
        }
        if(message==WM_TIMER && w==1){app->poll(window);return TRUE;}
        if(message==WM_DROPFILES){
            auto files=reinterpret_cast<HDROP>(w);
            wchar_t path[32768]{};
            if(!app->work.valid() && DragQueryFileW(files,0,path,std::size(path)))SetDlgItemTextW(window,ID_FILE,path);
            DragFinish(files);
            return TRUE;
        }
        if(message==WM_DRAWITEM && w==ID_PLOT){
            plot(*reinterpret_cast<DRAWITEMSTRUCT *>(l),app->result);
            return TRUE;
        }
        if(message==WM_CTLCOLORSTATIC) {
            auto id=GetDlgCtrlID(reinterpret_cast<HWND>(l));
            if(id==ID_WARNING || id==ID_TITLE || id==ID_STATUS) {
                auto dc=reinterpret_cast<HDC>(w);
                SetTextColor(dc,id==ID_WARNING?RGB(169,64,12):RGB(0,92,89));
                SetBkMode(dc,TRANSPARENT);
                return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_3DFACE));
            }
        }
    }catch(const std::exception &e){
        if(!app->work.valid())KillTimer(window,1);
        SetDlgItemTextW(window,ID_STATUS,wide(e.what()).c_str());
        return TRUE;
    }
    return FALSE;
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int) {
    SetProcessDPIAware();
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_LISTVIEW_CLASSES};
    if(!InitCommonControlsEx(&controls))return 1;
    Window app;
    return int(DialogBoxParamW(instance,MAKEINTRESOURCEW(ID_MAIN),nullptr,dialogProc,reinterpret_cast<LPARAM>(&app)));
}
