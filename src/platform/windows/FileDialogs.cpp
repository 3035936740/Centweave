// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/windows/FileDialogs.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <commdlg.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <stdexcept>
#include <algorithm>
namespace cw {
void openFolder(const std::filesystem::path &folder) {
    if (!std::filesystem::is_directory(folder))
        throw std::runtime_error("Recording folder is unavailable");
    const auto absolute=std::filesystem::absolute(folder);
    auto result=ShellExecuteW(nullptr,L"open",absolute.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result)<=32)
        throw std::runtime_error("Cannot open recording folder");
}

std::filesystem::path chooseAudioFile() {
    wchar_t filename[32768]{};
    OPENFILENAMEW d{};
    d.lStructSize = sizeof(d);
    d.lpstrFile = filename;
    d.nMaxFile = 32768;
    d.lpstrFilter = L"WAV / SF2\0*.wav;*.sf2\0WAV\0*.wav\0SoundFont\0*.sf2\0\0";
    d.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    return GetOpenFileNameW(&d) ? std::filesystem::path(filename) : std::filesystem::path{};
}
static std::filesystem::path scaleFileDialog(const wchar_t *filter) {
    wchar_t filename[32768]{};
    OPENFILENAMEW d{};
    d.lStructSize=sizeof(d); d.lpstrFile=filename; d.nMaxFile=32768;
    d.lpstrFilter=filter;
    d.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_EXPLORER;
    return GetOpenFileNameW(&d) ? std::filesystem::path(filename) : std::filesystem::path{};
}
std::filesystem::path chooseScaleFile() { return scaleFileDialog(L"Scala scale (.scl)\0*.scl\0\0"); }
std::filesystem::path chooseKeyboardMappingFile() { return scaleFileDialog(L"Scala keyboard mapping (.kbm)\0*.kbm\0\0"); }
static std::filesystem::path fileDialog(bool save, const wchar_t *filter, const wchar_t *ext) {
    wchar_t name[32768]{}; OPENFILENAMEW d{};d.lStructSize=sizeof(d);d.lpstrFile=name;d.nMaxFile=32768;
    d.lpstrFilter=filter;d.lpstrDefExt=ext;
    d.Flags=OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_EXPLORER|(save?OFN_OVERWRITEPROMPT:OFN_FILEMUSTEXIST);
    return (save?GetSaveFileNameW(&d):GetOpenFileNameW(&d))?std::filesystem::path(name):std::filesystem::path{};
}
std::filesystem::path chooseScaleExportFile(bool keyboardMapping) {
    auto path=fileDialog(true,keyboardMapping?L"Scala mapping (.kbm)\0*.kbm\0\0":L"Scala scale (.scl)\0*.scl\0\0",keyboardMapping?L"kbm":L"scl");
    auto ext=keyboardMapping?L".kbm":L".scl";
    auto upper=keyboardMapping?L".KBM":L".SCL";
    if(!path.empty() && path.extension()!=ext && path.extension()!=upper) path+=ext;
    return path;
}
std::filesystem::path choosePluginFile(){return fileDialog(false,L"Audio plugins\0*.clap;*.vst3\0CLAP\0*.clap\0VST3\0*.vst3\0\0",nullptr);}
std::filesystem::path chooseProjectFile(bool save) {return fileDialog(save,L"Centweave project\0*.cwv\0\0",L"cwv");}
std::filesystem::path chooseSpectralWavFile() { auto path=fileDialog(true,L"WAV audio\0*.wav\0\0",L"wav");if(!path.empty() && path.extension()!=L".wav" && path.extension()!=L".WAV")path+=L".wav";return path; }
std::filesystem::path chooseExportFile() {
    wchar_t name[32768]{}; OPENFILENAMEW d{};d.lStructSize=sizeof(d);d.lpstrFile=name;d.nMaxFile=32768;
    d.lpstrFilter=L"WAV audio\0*.wav\0OGG Vorbis\0*.ogg\0MP3 audio\0*.mp3\0MIDI notes\0*.mid\0\0";
    d.Flags=OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_EXPLORER;
    if(!GetSaveFileNameW(&d))return {};
    std::filesystem::path path(name);
    const wchar_t *extensions[]={L".wav",L".ogg",L".mp3",L".mid"};
    if(path.extension().empty())path+=extensions[std::clamp(int(d.nFilterIndex)-1,0,3)];
    return path;
}
std::filesystem::path chooseAudioFolder() {
    auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool uninit = SUCCEEDED(hr);
    struct Cleanup {
        bool active;
        ~Cleanup() {
            if (active)
                CoUninitialize();
        }
    } cleanup{uninit};
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
        throw std::runtime_error("Cannot initialize folder dialog");
    IFileOpenDialog *dialog = nullptr;
    hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&dialog));
    if (FAILED(hr))
        throw std::runtime_error("Cannot open folder chooser");
    struct Release {
        IFileOpenDialog *p;
        ~Release() {
            p->Release();
        }
    } release{dialog};
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (FAILED(dialog->Show(nullptr)))
        return {};
    IShellItem *item = nullptr;
    if (FAILED(dialog->GetResult(&item)))
        return {};
    PWSTR name = nullptr;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, &name);
    item->Release();
    if (FAILED(hr))
        return {};
    std::filesystem::path path(name);
    CoTaskMemFree(name);
    return path;
}
} // namespace cw
