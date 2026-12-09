// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "EdoCompatibility.h"

#include <windows.h>
#include <commctrl.h>

#include <limits>
#include <optional>
#include <string>

#ifdef _MSC_VER
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {

constexpr wchar_t windowClass[] = L"CentweaveEdoCompatibility";
constexpr wchar_t windowTitle[] = L"可用平均律";
constexpr int clientWidth = 468;
constexpr int clientHeight = 658;
constexpr DWORD windowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

struct Window {
    UINT dpi;
    HFONT font;
    bool highContrast;
    HWND input = nullptr;
    HWND choices = nullptr;
    HWND status = nullptr;
    HWND fiveHeading = nullptr;
    HWND sevenHeading = nullptr;
    HWND fiveTable = nullptr;
    HWND sevenTable = nullptr;

    int px(int logical) const { return MulDiv(logical, static_cast<int>(dpi), 96); }
};

HWND control(HWND parent, const Window &window, const wchar_t *kind, const wchar_t *title,
             DWORD style, int x, int y, int width, int height, DWORD exStyle = 0) {
    const auto handle = CreateWindowExW(exStyle, kind, title, WS_CHILD | WS_VISIBLE | style,
                                        window.px(x), window.px(y), window.px(width), window.px(height),
                                        parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(handle, WM_SETFONT, reinterpret_cast<WPARAM>(window.font), FALSE);
    return handle;
}

HWND intervalTable(HWND parent, const Window &window, int y, int height) {
    const auto table = control(parent, window, WC_LISTVIEWW, L"",
                               WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_NOSORTHEADER,
                               16, y, 436, height, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(table, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const wchar_t *const headings[] = {L"音程比", L"战术映射（步）", L"战略映射（步）"};
    constexpr int widths[] = {132, 137, 137};
    for (int i = 0; i < 3; ++i) {
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        column.pszText = const_cast<wchar_t *>(headings[i]);
        column.cx = window.px(widths[i]);
        column.fmt = i == 0 ? LVCFMT_LEFT : LVCFMT_RIGHT;
        ListView_InsertColumn(table, i, &column);
    }
    return table;
}

HWND availableDivisions(HWND parent, const Window &window) {
    const auto combo = control(parent, window, WC_COMBOBOXW, L"",
                               WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                               296, 16, 156, 280);
    SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"可用等分数"));
    for (int edo = 1; edo <= 118; ++edo) {
        const auto report = cw::checkEdoCompatibility(edo);
        if (!report.usable) continue;
        auto label = std::to_wstring(edo) + L" EDO";
        if (report.passesBoth()) label += L"  (5/7)";
        const auto index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (index >= 0) SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(index), edo);
    }
    SendMessageW(combo, CB_SETCURSEL, 0, 0);
    return combo;
}

std::optional<int> readDivisions(HWND input) {
    const auto length = GetWindowTextLengthW(input);
    if (length < 1 || length > 10) return {};
    wchar_t text[11]{};
    GetWindowTextW(input, text, 11);
    int value = 0;
    for (int i = 0; i < length; ++i) {
        const int digit = text[i] - L'0';
        if (digit < 0 || digit > 9 || value > (std::numeric_limits<int>::max() - digit) / 10)
            return {};
        value = value * 10 + digit;
    }
    if (value == 0) return {};
    return value;
}

template <std::size_t N>
void showIntervals(HWND table, const std::array<cw::EdoIntervalMapping, N> &rows) {
    SendMessageW(table, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(table);
    for (const auto &row : rows) {
        if (row.ratio.empty()) break;
        std::wstring ratio(row.ratio.begin(), row.ratio.end());
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = ListView_GetItemCount(table);
        item.pszText = ratio.data();
        item.lParam = row.tactical != row.strategic;
        const int index = ListView_InsertItem(table, &item);
        if (index < 0) break;
        auto tactical = std::to_wstring(row.tactical);
        auto strategic = std::to_wstring(row.strategic);
        ListView_SetItemText(table, index, 1, tactical.data());
        ListView_SetItemText(table, index, 2, strategic.data());
    }
    SendMessageW(table, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(table, nullptr, TRUE);
}

void update(Window &window) {
    const auto divisions = readDivisions(window.input);
    const auto report = cw::checkEdoCompatibility(divisions.value_or(0));

    std::wstring status = L"请输入 1 至 2147483647 之间的整数";
    if (divisions) {
        if (*divisions == 7) status = L"7-EDO · 按原规则排除";
        else if (report.passesBoth()) status = L"可用平均律 · 5/7";
        else if (report.usable) status = L"可用平均律 · 五限";
        else status = L"平均律判定未通过";
    }
    SetWindowTextW(window.status, status.c_str());
    const auto five = divisions ? L"五限音程   " + std::to_wstring(report.matches) + L"/11" : L"五限音程";
    const auto seven = divisions ? L"含 7 的音程   " + std::to_wstring(report.septimalMatches) + L"/6" : L"含 7 的音程";
    SetWindowTextW(window.fiveHeading, five.c_str());
    SetWindowTextW(window.sevenHeading, seven.c_str());
    showIntervals(window.fiveTable, report.intervals);
    showIntervals(window.sevenTable, report.septimalIntervals);
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto *window = reinterpret_cast<Window *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE:
        control(hwnd, *window, L"STATIC", L"每八度等分数", SS_CENTERIMAGE, 16, 16, 124, 28);
        window->input = control(hwnd, *window, L"EDIT", L"24", WS_TABSTOP | ES_RIGHT | ES_AUTOHSCROLL,
                                144, 16, 130, 28, WS_EX_CLIENTEDGE);
        window->choices = availableDivisions(hwnd, *window);
        window->status = control(hwnd, *window, L"STATIC", L"", SS_CENTERIMAGE, 16, 54, 436, 28);
        window->fiveHeading = control(hwnd, *window, L"STATIC", L"", SS_CENTERIMAGE, 16, 90, 436, 28);
        window->fiveTable = intervalTable(hwnd, *window, 120, 288);
        window->sevenHeading = control(hwnd, *window, L"STATIC", L"", SS_CENTERIMAGE, 16, 419, 436, 28);
        window->sevenTable = intervalTable(hwnd, *window, 449, 173);
        control(hwnd, *window, L"STATIC", L"5/7 表示两组映射均通过。", SS_CENTERIMAGE, 16, 627, 436, 24);
        if (!window->input || !window->choices || !window->status || !window->fiveHeading || !window->sevenHeading ||
            !window->fiveTable || !window->sevenTable)
            return -1;
        update(*window);
        return 0;
    case WM_COMMAND: {
        const auto source = reinterpret_cast<HWND>(lParam);
        if (source && source == window->input && HIWORD(wParam) == EN_CHANGE) {
            update(*window);
        } else if (source && source == window->choices && HIWORD(wParam) == CBN_SELENDOK) {
            const auto index = SendMessageW(source, CB_GETCURSEL, 0, 0);
            if (index > 0) {
                const auto edo = SendMessageW(source, CB_GETITEMDATA, static_cast<WPARAM>(index), 0);
                SetWindowTextW(window->input, std::to_wstring(edo).c_str());
                SendMessageW(source, CB_SETCURSEL, 0, 0);
            }
        }
        return 0;
    }
    case WM_NOTIFY: {
        const auto *header = reinterpret_cast<const NMHDR *>(lParam);
        if (header->code != NM_CUSTOMDRAW ||
            (header->hwndFrom != window->fiveTable && header->hwndFrom != window->sevenTable))
            break;
        auto *draw = reinterpret_cast<NMLVCUSTOMDRAW *>(lParam);
        if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && draw->nmcd.lItemlParam &&
            !(draw->nmcd.uItemState & CDIS_SELECTED) && !window->highContrast) {
            draw->clrText = RGB(160, 70, 0);
            return CDRF_NEWFONT;
        }
        return CDRF_DODEFAULT;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    const UINT dpi = GetDpiForSystem();
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
    if (!InitCommonControlsEx(&controls)) return 1;

    const auto font = CreateFontW(-MulDiv(10, static_cast<int>(dpi), 72), 0, 0, 0, FW_NORMAL,
                                  FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH,
                                  L"Microsoft YaHei UI");
    HIGHCONTRASTW contrast{sizeof(contrast)};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
    Window window{dpi, font, (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0};
    WNDCLASSW registration{};
    registration.lpfnWndProc = windowProc;
    registration.hInstance = instance;
    registration.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    registration.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    registration.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    registration.lpszClassName = windowClass;
    if (!RegisterClassW(&registration)) {
        DeleteObject(font);
        return 1;
    }

    RECT bounds{0, 0, window.px(clientWidth), window.px(clientHeight)};
    AdjustWindowRectExForDpi(&bounds, windowStyle, FALSE, 0, dpi);
    const auto hwnd = CreateWindowExW(0, windowClass, windowTitle, windowStyle,
                                      CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left,
                                      bounds.bottom - bounds.top, nullptr, nullptr, instance, &window);
    if (!hwnd) {
        DeleteObject(font);
        return 1;
    }
    ShowWindow(hwnd, show);
    SetFocus(window.input);
    SendMessageW(window.input, EM_SETSEL, 0, -1);

    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(hwnd, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    DeleteObject(font);
    return result < 0 ? 1 : static_cast<int>(message.wParam);
}
