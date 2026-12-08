// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/FileDialogs.h"
#include "platform/LocalFileOperation.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "platform/windows/WindowOwner.h"
#include "platform/windows/ModalWindows.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlguid.h>
#include <array>
#include <memory>
#include <stdexcept>
#include <algorithm>
#include <type_traits>
namespace cw {
void openFolder(const std::filesystem::path &folder) {
    if (!std::filesystem::is_directory(folder))
        throw std::runtime_error("Recording folder is unavailable");
    const auto absolute=std::filesystem::absolute(folder);
    auto result=ShellExecuteW(nullptr,L"open",absolute.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result)<=32)
        throw std::runtime_error("Cannot open recording folder");
}

struct ReleaseShellItem {
    void operator()(IUnknown *value) const noexcept { value->Release(); }
};

namespace {
class ShellApartment {
public:
    ShellApartment() {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
            throw std::runtime_error("Cannot initialize Windows file operations");
    }
    ~ShellApartment() { CoUninitialize(); }
    ShellApartment(const ShellApartment &) = delete;
    ShellApartment &operator=(const ShellApartment &) = delete;
};

auto shellItemId(const std::filesystem::path &path) {
    PIDLIST_ABSOLUTE raw = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &raw, 0, nullptr)) || !raw)
        throw std::runtime_error("Cannot identify the file in Windows Explorer");
    return std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, decltype(&CoTaskMemFree)>(raw, CoTaskMemFree);
}

struct ShellMenuMessages {
    std::unique_ptr<IContextMenu3, ReleaseShellItem> extended;
    std::unique_ptr<IContextMenu2, ReleaseShellItem> basic;
};

LRESULT CALLBACK forwardShellMenuMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR, DWORD_PTR data) {
    const auto &menu = *reinterpret_cast<const ShellMenuMessages *>(data);
    const bool ownerDraw = (message == WM_DRAWITEM || message == WM_MEASUREITEM) && wParam == 0;
    if (message == WM_INITMENUPOPUP || message == WM_MENUCHAR || ownerDraw) {
        if (menu.extended) {
            LRESULT result = 0;
            if (menu.extended->HandleMenuMsg2(message, wParam, lParam, &result) == S_OK)
                return message == WM_MENUCHAR ? result : (ownerDraw ? TRUE : 0);
        } else if (menu.basic && message != WM_MENUCHAR && menu.basic->HandleMenuMsg(message, wParam, lParam) == S_OK)
            return ownerDraw ? TRUE : 0;
    }
    return DefSubclassProc(window, message, wParam, lParam);
}

UINT trackShellMenu(HWND owner, HMENU menu, IContextMenu &handler, POINT position) {
    ShellMenuMessages messages;
    IContextMenu3 *extended = nullptr;
    if (SUCCEEDED(handler.QueryInterface(IID_PPV_ARGS(&extended)))) messages.extended.reset(extended);
    if (!messages.extended) {
        IContextMenu2 *basic = nullptr;
        if (SUCCEEDED(handler.QueryInterface(IID_PPV_ARGS(&basic)))) messages.basic.reset(basic);
    }
    const auto key = reinterpret_cast<UINT_PTR>(&messages);
    if (!SetWindowSubclass(owner, forwardShellMenuMessage, key, key))
        throw std::runtime_error("Cannot display the Windows file menu");
    struct MenuSubclass {
        HWND owner;
        UINT_PTR key;
        ~MenuSubclass() { RemoveWindowSubclass(owner, forwardShellMenuMessage, key); }
    } subclass{owner, key};
    return UINT(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, position.x, position.y, owner, nullptr));
}

std::wstring shellVerb(IContextMenu &context, UINT command) {
    std::array<wchar_t, 128> wide{};
    if (context.GetCommandString(command, GCS_VERBW, nullptr, reinterpret_cast<char *>(wide.data()), UINT(wide.size())) == S_OK && wide.front()) {
        wide.back() = L'\0';
        return wide.data();
    }
    std::array<char, 128> ansi{};
    if (context.GetCommandString(command, GCS_VERBA, nullptr, ansi.data(), UINT(ansi.size())) != S_OK || !ansi.front()) return {};
    ansi.back() = '\0';
    return {ansi.begin(), std::find(ansi.begin(), ansi.end(), '\0')};
}

bool shellVerbEquals(const std::wstring &verb, const wchar_t *expected) {
    return CompareStringOrdinal(verb.c_str(), -1, expected, -1, TRUE) == CSTR_EQUAL;
}
} // namespace

bool fileContextMenuAvailable() noexcept { return applicationWindowOwner() != nullptr; }

FileContextMenuResult showFileContextMenu(const std::filesystem::path &path) {
    const auto owner = applicationWindowOwner();
    if (!owner) throw std::runtime_error("Windows file menu requires an application window");
    const ShellApartment apartment;
    const auto pidl = shellItemId(localFileOperationPath(path));
    IShellFolder *rawParent = nullptr;
    PCUITEMID_CHILD child = nullptr;
    if (FAILED(SHBindToParent(pidl.get(), IID_PPV_ARGS(&rawParent), &child)) || !child)
        throw std::runtime_error("Cannot access the Windows file menu");
    const std::unique_ptr<IShellFolder, ReleaseShellItem> parent(rawParent);
    IContextMenu *rawContext = nullptr;
    if (FAILED(parent->GetUIObjectOf(owner, 1, &child, IID_IContextMenu, nullptr, reinterpret_cast<void **>(&rawContext))))
        throw std::runtime_error("Cannot access the Windows file menu");
    const std::unique_ptr<IContextMenu, ReleaseShellItem> context(rawContext);
    const auto menu = CreatePopupMenu();
    if (!menu) throw std::runtime_error("Cannot display the Windows file menu");
    struct NativeMenu { HMENU menu; ~NativeMenu() { DestroyMenu(menu); } } ownedMenu{menu};
    constexpr UINT firstCommand = 1, lastCommand = 0x7fff;
    const auto populated = context->QueryContextMenu(menu, 0, firstCommand, lastCommand, CMF_NORMAL);
    if (FAILED(populated)) throw std::runtime_error("Cannot populate the Windows file menu");
    POINT position{};
    if (!GetCursorPos(&position)) throw std::runtime_error("Cannot locate the pointer for the Windows file menu");
    const ModalPluginWindows modal;
    const auto picked = trackShellMenu(owner, menu, *context, position);
    if (!picked) return FileContextMenuResult::Dismissed;
    if (picked < firstCommand || picked - firstCommand >= HRESULT_CODE(populated))
        throw std::runtime_error("Windows returned an unknown file command");
    const auto command = picked - firstCommand;
    const auto verb = shellVerb(*context, command);
    if (shellVerbEquals(verb, L"delete") || shellVerbEquals(verb, L"permanentdelete") || shellVerbEquals(verb, L"deletepermanently"))
        return FileContextMenuResult::RecycleRequested;
    // Do not invoke an unidentified command: some extensions omit canonical verbs.
    if (verb.empty()) throw std::runtime_error("Windows did not identify this file command");
    CMINVOKECOMMANDINFOEX invoke{};
    invoke.cbSize = sizeof(invoke);
    invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
    invoke.hwnd = owner;
    invoke.lpVerb = MAKEINTRESOURCEA(command);
    invoke.lpVerbW = MAKEINTRESOURCEW(command);
    invoke.nShow = SW_SHOWNORMAL;
    invoke.ptInvoke = position;
    const auto result = context->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO *>(&invoke));
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return FileContextMenuResult::Dismissed;
    if (FAILED(result)) throw std::runtime_error("Windows could not run this file command");
    return FileContextMenuResult::Invoked;
}

void revealInFileManager(const std::filesystem::path &path) {
    const auto absolute = localFileOperationPath(path);
    const ShellApartment apartment;
    if (std::filesystem::is_directory(absolute)) {
        const auto result = ShellExecuteW(applicationWindowOwner(), L"open", absolute.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(result) <= 32) throw std::runtime_error("Cannot open the folder in Windows Explorer");
    } else {
        const auto pidl = shellItemId(absolute);
        if (FAILED(SHOpenFolderAndSelectItems(pidl.get(), 0, nullptr, 0)))
            throw std::runtime_error("Cannot select the file in Windows Explorer");
    }
}

void moveToRecycleBin(const std::filesystem::path &path) {
    const auto absolute = recyclableLocalPath(path);
    const auto attributes = GetFileAttributesW(absolute.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        GetDriveTypeW(absolute.root_path().c_str()) != DRIVE_FIXED)
        throw std::runtime_error("This item cannot be moved to the Recycle Bin");
    const ShellApartment apartment;
    IShellItem *rawItem = nullptr;
    if (FAILED(SHCreateItemFromParsingName(absolute.c_str(), nullptr, IID_PPV_ARGS(&rawItem))))
        throw std::runtime_error("Cannot identify the file in Windows Explorer");
    const std::unique_ptr<IShellItem, ReleaseShellItem> item(rawItem);
    IShellItem *rawParent = nullptr;
    if (FAILED(item->GetParent(&rawParent))) throw std::runtime_error("Cannot access the file's parent folder");
    const std::unique_ptr<IShellItem, ReleaseShellItem> parent(rawParent);
    ITransferSource *rawSource = nullptr;
    if (FAILED(parent->BindToHandler(nullptr, BHID_Transfer, IID_PPV_ARGS(&rawSource))))
        throw std::runtime_error("This item cannot be moved to the Recycle Bin");
    const std::unique_ptr<ITransferSource, ReleaseShellItem> source(rawSource);
    IShellItem *rawRecycleBin = nullptr;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&rawRecycleBin))))
        throw std::runtime_error("Cannot access the Windows Recycle Bin");
    const std::unique_ptr<IShellItem, ReleaseShellItem> recycleBin(rawRecycleBin);
    IShellItem *rawRecycled = nullptr;
    // Use the explicit recycle operation. A delete operation may fall back to permanent removal.
    const auto result = source->RecycleItem(item.get(), recycleBin.get(), TSF_NORMAL, &rawRecycled);
    const std::unique_ptr<IShellItem, ReleaseShellItem> recycled(rawRecycled);
    if (result != S_OK || !recycled) throw std::runtime_error("This item could not be moved to the Recycle Bin");
}

} // namespace cw
