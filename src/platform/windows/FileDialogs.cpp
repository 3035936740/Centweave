// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/FileDialogs.h"
#include "platform/LocalFileOperation.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "platform/windows/WindowOwner.h"
#include "platform/windows/ModalWindows.h"

#include <commdlg.h>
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
namespace {
class NativeFileDialogPresentation {
    HWINEVENTHOOK hook_ = nullptr;

    static void CALLBACK onShow(HWINEVENTHOOK, DWORD, HWND dialog, LONG object, LONG child, DWORD, DWORD) noexcept {
        if (!dialog || object != OBJID_WINDOW || child != CHILDID_SELF || !IsWindowVisible(dialog)) return;
        const auto owner = applicationWindowOwner();
        if (!owner || dialog == owner || GetAncestor(dialog, GA_ROOT) != dialog ||
            GetAncestor(dialog, GA_ROOTOWNER) != owner) return;
        wchar_t className[16]{};
        if (!GetClassNameW(dialog, className, 16) || lstrcmpW(className, L"#32770") != 0) return;

        RECT rect{};
        if (!GetWindowRect(dialog, &rect)) return;
        // Recover a caption restored outside the work area after a monitor change.
        RECT caption = rect;
        caption.bottom = std::min(caption.bottom, caption.top + GetSystemMetrics(SM_CYCAPTION));
        MONITORINFO monitor{sizeof(MONITORINFO)};
        RECT visible{};
        UINT flags = SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_NOACTIVATE;
        if (GetMonitorInfoW(MonitorFromRect(&caption, MONITOR_DEFAULTTONEAREST), &monitor) &&
            IntersectRect(&visible, &caption, &monitor.rcWork) &&
            visible.right - visible.left >= 48 && visible.bottom - visible.top >= 8) {
            flags |= SWP_NOMOVE;
        } else if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto &work = monitor.rcWork;
            rect.left = work.left + std::max(0L, (work.right - work.left - (rect.right - rect.left)) / 2);
            rect.top = work.top + std::max(0L, (work.bottom - work.top - (rect.bottom - rect.top)) / 2);
        } else {
            flags |= SWP_NOMOVE;
        }

        const auto foreground = GetForegroundWindow();
        if (foreground && GetAncestor(foreground, GA_ROOTOWNER) != owner) {
            if (!(flags & SWP_NOMOVE))
                SetWindowPos(dialog, nullptr, rect.left, rect.top, 0, 0, flags | SWP_NOZORDER);
            return;
        }
        // Run after showing the chooser so the shell cannot overwrite its initial activation.
        SetWindowPos(dialog, HWND_TOP, rect.left, rect.top, 0, 0, flags);
        if (foreground != dialog) SetForegroundWindow(dialog);
    }

public:
    NativeFileDialogPresentation() {
        if (applicationWindowOwner())
            hook_ = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, onShow,
                                   GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
    }
    ~NativeFileDialogPresentation() { if (hook_) UnhookWinEvent(hook_); }
    NativeFileDialogPresentation(const NativeFileDialogPresentation &) = delete;
    NativeFileDialogPresentation &operator=(const NativeFileDialogPresentation &) = delete;
};
}

void openFolder(const std::filesystem::path &folder) {
    if (!std::filesystem::is_directory(folder))
        throw std::runtime_error("Recording folder is unavailable");
    const auto absolute=std::filesystem::absolute(folder);
    auto result=ShellExecuteW(nullptr,L"open",absolute.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result)<=32)
        throw std::runtime_error("Cannot open recording folder");
}

static std::filesystem::path fileDialog(bool save, const wchar_t *filter,
                                       const std::filesystem::path &initialDirectory,
                                       const wchar_t *defaultExtension = nullptr, DWORD *selectedFilter = nullptr) {
    wchar_t filename[32768]{};
    OPENFILENAMEW d{};
    d.lStructSize = sizeof(d);
    d.hwndOwner = applicationWindowOwner();
    d.lpstrFile = filename;
    d.nMaxFile = 32768;
    d.lpstrFilter = filter;
    d.lpstrDefExt = defaultExtension;
    d.lpstrInitialDir = initialDirectory.empty() ? nullptr : initialDirectory.c_str();
    d.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (!(save ? GetSaveFileNameW(&d) : GetOpenFileNameW(&d))) return {};
    if (selectedFilter) *selectedFilter = d.nFilterIndex;
    return std::filesystem::path(filename);
}
static std::filesystem::path chooseScaleExportFile(bool keyboardMapping, const std::filesystem::path &directory) {
    auto path=fileDialog(true,keyboardMapping?L"Scala mapping (.kbm)\0*.kbm\0\0":L"Scala scale (.scl)\0*.scl\0\0",
                         directory,keyboardMapping?L"kbm":L"scl");
    auto ext=keyboardMapping?L".kbm":L".scl";
    auto upper=keyboardMapping?L".KBM":L".SCL";
    if(!path.empty() && path.extension()!=ext && path.extension()!=upper) path+=ext;
    return path;
}
static std::filesystem::path chooseSpectralWavFile(const std::filesystem::path &directory) {
    auto path=fileDialog(true,L"WAV audio\0*.wav\0\0",directory,L"wav");
    if(!path.empty() && path.extension()!=L".wav" && path.extension()!=L".WAV")path+=L".wav";
    return path;
}
static std::filesystem::path chooseExportFile(const std::filesystem::path &directory) {
    DWORD selectedFilter = 0;
    auto path = fileDialog(true,L"WAV audio\0*.wav\0OGG Vorbis\0*.ogg\0MP3 audio\0*.mp3\0MIDI notes\0*.mid\0\0",
                           directory,nullptr,&selectedFilter);
    const wchar_t *extensions[]={L".wav",L".ogg",L".mp3",L".mid"};
    if(!path.empty() && path.extension().empty())path+=extensions[std::clamp(int(selectedFilter)-1,0,3)];
    return path;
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

static std::filesystem::path chooseShellItem(FileDialogKind kind, const std::filesystem::path &directory) {
    const bool folder = kind == FileDialogKind::Folder;
    const bool save = kind == FileDialogKind::ProjectSave;
    const auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct Apartment {
        bool initialized;
        ~Apartment() { if (initialized) CoUninitialize(); }
    } apartment{SUCCEEDED(hr)};
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
        throw std::runtime_error("Cannot initialize Windows file dialog");

    IFileDialog *rawDialog = nullptr;
    const auto &dialogClass = save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    if (FAILED(CoCreateInstance(dialogClass, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rawDialog))))
        throw std::runtime_error("Cannot open Windows file dialog");
    std::unique_ptr<IFileDialog, ReleaseShellItem> dialog(rawDialog);
    if (!folder) {
        // Opening and saving projects share their history, isolated from asset pickers.
        constexpr GUID projectDialogId{0x0d4cab42, 0xb88d, 0x4532, {0x89, 0x38, 0x80, 0x56, 0xa8, 0x35, 0xaa, 0x19}};
        const COMDLG_FILTERSPEC type{L"Centweave project", L"*.cwv"};
        if (FAILED(dialog->SetClientGuid(projectDialogId)) ||
            FAILED(dialog->SetFileTypes(1, &type)) ||
            FAILED(dialog->SetDefaultExtension(L"cwv")))
            throw std::runtime_error("Cannot configure Windows project dialog");

        IShellItem *documents = nullptr;
        if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&documents)))) {
            std::unique_ptr<IShellItem, ReleaseShellItem> defaultDirectory(documents);
            dialog->SetDefaultFolder(defaultDirectory.get());
        }
    }

    FILEOPENDIALOGOPTIONS options{};
    if (FAILED(dialog->GetOptions(&options)))
        throw std::runtime_error("Cannot read Windows file dialog options");
    const auto purpose = folder ? FOS_PICKFOLDERS : save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST;
    if (FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR | purpose)))
        throw std::runtime_error("Cannot configure Windows file dialog options");
    if (!directory.empty()) {
        IShellItem *rawInitialFolder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(directory.c_str(), nullptr, IID_PPV_ARGS(&rawInitialFolder)))) {
            const std::unique_ptr<IShellItem, ReleaseShellItem> initialFolder(rawInitialFolder);
            dialog->SetFolder(initialFolder.get());
        }
    }
    if (FAILED(dialog->Show(applicationWindowOwner())))
        return {};

    IShellItem *rawItem = nullptr;
    if (FAILED(dialog->GetResult(&rawItem)))
        return {};
    std::unique_ptr<IShellItem, ReleaseShellItem> item(rawItem);
    PWSTR rawName = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawName)))
        return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> name(rawName, CoTaskMemFree);
    return std::filesystem::path(name.get());
}
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind kind, const std::filesystem::path &initialDirectory) {
    ModalPluginWindows modal;
    const NativeFileDialogPresentation presentation;
    const auto directory = existingDialogDirectory(initialDirectory);
    switch(kind) {
    case FileDialogKind::InstrumentFile:
        // The built-in browser can select VST3 bundle directories alongside audio files.
        return std::nullopt;
    case FileDialogKind::AudioClip:
        return fileDialog(false,L"Audio files\0*.wav;*.flac;*.ogg;*.mp3;*.aif;*.aiff\0\0",directory);
    case FileDialogKind::AudioFile:
        return fileDialog(false,L"Audio and SoundFont\0*.wav;*.flac;*.ogg;*.mp3;*.aif;*.aiff;*.sf2\0"
            L"Audio files\0*.wav;*.flac;*.ogg;*.mp3;*.aif;*.aiff\0SoundFont\0*.sf2\0\0",directory);
    case FileDialogKind::PluginFile: return fileDialog(false,L"Audio plugins\0*.clap;*.vst3\0CLAP\0*.clap\0VST3\0*.vst3\0\0",directory);
    case FileDialogKind::RasterSfx: return fileDialog(false,L"RasterTone SFX\0*.json;*.jsonl\0\0",directory);
    case FileDialogKind::RasterToneBank: return fileDialog(false,L"RasterTone tone bank\0*.vstpreset;*.xml;*.bin;*.json\0\0",directory);
    case FileDialogKind::WorkspaceExtension: return fileDialog(false,L"Centweave workspace extension\0*.zip;*.rar;*.7z\0\0",directory,L"zip");
    case FileDialogKind::LanguagePack: return fileDialog(false,L"Centweave language pack\0*.json\0\0",directory,L"json");
    case FileDialogKind::ThemePack: return fileDialog(false,L"Centweave theme pack\0*.cwt;*.zip\0\0",directory,L"cwt");
    case FileDialogKind::ScaleFile: return fileDialog(false,L"Scala scale (.scl)\0*.scl\0\0",directory);
    case FileDialogKind::KeyboardMappingFile: return fileDialog(false,L"Scala keyboard mapping (.kbm)\0*.kbm\0\0",directory);
    case FileDialogKind::ScaleExport: return chooseScaleExportFile(false,directory);
    case FileDialogKind::KeyboardMappingExport: return chooseScaleExportFile(true,directory);
    case FileDialogKind::AdditivePresetOpen: return fileDialog(false,L"Centweave additive preset (.cwa)\0*.cwa\0\0",directory,L"cwa");
    case FileDialogKind::AdditivePresetSave: return fileDialog(true,L"Centweave additive preset (.cwa)\0*.cwa\0\0",directory,L"cwa");
    case FileDialogKind::CustomScaleOpen: return fileDialog(false,L"Centweave scale (.cws)\0*.cws\0\0",directory,L"cws");
    case FileDialogKind::CustomScaleSave: return fileDialog(true,L"Centweave scale (.cws)\0*.cws\0\0",directory,L"cws");
    case FileDialogKind::InstrumentKeyLabelsOpen: return fileDialog(false,L"Centweave key labels (.cwkeys)\0*.cwkeys\0\0",directory,L"cwkeys");
    case FileDialogKind::InstrumentKeyLabelsSave: return fileDialog(true,L"Centweave key labels (.cwkeys)\0*.cwkeys\0\0",directory,L"cwkeys");
    case FileDialogKind::PresetOpen: return fileDialog(false,L"Centweave preset (.cwpreset)\0*.cwpreset\0\0",directory,L"cwpreset");
    case FileDialogKind::PresetSave: return fileDialog(true,L"Centweave preset (.cwpreset)\0*.cwpreset\0\0",directory,L"cwpreset");
    case FileDialogKind::ProjectOpen:
    case FileDialogKind::ProjectSave:
    case FileDialogKind::Folder: return chooseShellItem(kind,directory);
    case FileDialogKind::ExportFile: return chooseExportFile(directory);
    case FileDialogKind::ExportWav: return fileDialog(true, L"WAV audio\0*.wav\0\0", directory, L"wav");
    case FileDialogKind::ExportFlac: return fileDialog(true, L"FLAC audio\0*.flac\0\0", directory, L"flac");
    case FileDialogKind::ExportOgg: return fileDialog(true, L"OGG Vorbis\0*.ogg\0\0", directory, L"ogg");
    case FileDialogKind::ExportMp3: return fileDialog(true, L"MP3 audio\0*.mp3\0\0", directory, L"mp3");
    case FileDialogKind::ExportM4a: return fileDialog(true, L"M4A audio\0*.m4a\0\0", directory, L"m4a");
    case FileDialogKind::ExportMidi: return fileDialog(true, L"MIDI files\0*.mid;*.midi\0\0", directory, L"mid");
    case FileDialogKind::OpenScoreMidi: return fileDialog(false, L"MIDI files\0*.mid;*.midi\0\0", directory);
    case FileDialogKind::OpenScoreBackdrop: return fileDialog(false, L"PNG image\0*.png\0\0", directory);
    case FileDialogKind::ExportScoreVideo: return fileDialog(true, L"MP4 video\0*.mp4\0\0", directory, L"mp4");
    case FileDialogKind::SpectralWav: return chooseSpectralWavFile(directory);
    case FileDialogKind::SysExSave: return fileDialog(true,L"MIDI SysEx (.syx)\0*.syx\0\0",directory,L"syx");
    }
    return std::filesystem::path{};
}
} // namespace cw
