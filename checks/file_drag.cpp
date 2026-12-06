#include "shell_actions.hpp"

#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

std::string Contents(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool CheckFormats(IDataObject* data, const fs::path& path) {
    FORMATETC id_list{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST)), nullptr,
        DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    if (data->QueryGetData(&id_list) != S_OK) return false;

    FORMATETC files{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (FAILED(data->GetData(&files, &medium))) return false;
    const auto drop = static_cast<HDROP>(medium.hGlobal);
    std::wstring name(DragQueryFileW(drop, 0, nullptr, 0) + 1, L'\0');
    const auto length = DragQueryFileW(drop, 0, name.data(), static_cast<UINT>(name.size()));
    const bool selected_item = DragQueryFileW(drop, UINT_MAX, nullptr, 0) == 1 &&
        std::wstring_view(name.data(), length) == path.native();
    ReleaseStgMedium(&medium);

    FORMATETC preferred{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)),
        nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    if (FAILED(data->GetData(&preferred, &medium))) return false;
    const auto* value = static_cast<const DWORD*>(GlobalLock(medium.hGlobal));
    const bool copy = value && *value == DROPEFFECT_COPY;
    if (value) GlobalUnlock(medium.hGlobal);
    ReleaseStgMedium(&medium);
    return selected_item && copy;
}

bool DropInto(IDropTarget* folder, const fs::path& source, const fs::path& destination) {
    ComPtr<IDataObject> data;
    if (FAILED(palette::CreateFileCopyData(source.native(), &data)) || !CheckFormats(data.Get(), source)) return false;
    // Keep the Explorer folder handler synchronous in this short-lived test.
    ComPtr<IDataObjectAsyncCapability> async;
    if (SUCCEEDED(data.As(&async))) async->SetAsyncMode(FALSE);
    const POINTL point{};
    DWORD effect = DROPEFFECT_COPY;
    if (FAILED(folder->DragEnter(data.Get(), MK_LBUTTON, point, &effect)) || effect != DROPEFFECT_COPY) return false;
    folder->DragLeave();
    if (fs::exists(destination / source.filename())) return false;
    effect = DROPEFFECT_COPY;
    if (FAILED(folder->DragEnter(data.Get(), MK_LBUTTON, point, &effect)) || effect != DROPEFFECT_COPY) return false;
    effect = DROPEFFECT_COPY;
    const auto hr = folder->Drop(data.Get(), 0, point, &effect);
    if (FAILED(hr) || effect != DROPEFFECT_COPY) {
        std::printf("drop HRESULT=%08lX effect=%lu\n", static_cast<unsigned long>(hr), effect);
        return false;
    }
    return fs::exists(source) && fs::exists(destination / source.filename());
}

bool Check(const fs::path& root) {
    const auto source = root / L"원본";
    const auto destination = root / L"받는 폴더";
    fs::create_directory(source);
    fs::create_directory(destination);
    const auto file = source / L"검색 결과 문서.txt";
    const auto directory = source / L"작업 폴더";
    const auto nested = fs::path(L"하위") / L"내용.txt";
    fs::create_directories(directory / nested.parent_path());
    std::ofstream(file, std::ios::binary) << "file payload\n";
    std::ofstream(directory / nested, std::ios::binary) << "nested payload\n";
    const auto shortcut = source / L"문서 바로가기.lnk";
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&persist)) || FAILED(link->SetPath(file.c_str())) || FAILED(persist->Save(shortcut.c_str(), TRUE)))
        return false;
    const auto link_bytes = Contents(shortcut);
    ComPtr<IShellItem> shell_folder;
    ComPtr<IDropTarget> target;
    if (FAILED(SHCreateItemFromParsingName(destination.c_str(), nullptr, IID_PPV_ARGS(&shell_folder))) ||
        FAILED(shell_folder->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&target)))) return false;
    for (const auto& item : {file, directory, shortcut})
        if (!DropInto(target.Get(), item, destination)) return false;

    return Contents(file) == "file payload\n" && Contents(destination / file.filename()) == "file payload\n" &&
        Contents(directory / nested) == "nested payload\n" && Contents(destination / directory.filename() / nested) == "nested payload\n" &&
        !link_bytes.empty() && link_bytes == Contents(shortcut) && link_bytes == Contents(destination / shortcut.filename());
}

} // namespace

int wmain() {
    if (FAILED(OleInitialize(nullptr))) return 1;
    const auto root = fs::temp_directory_path() / (L"FileGleam-drop-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    bool passed = false;
    std::error_code error;
    if (fs::create_directory(root, error)) {
        try { passed = Check(root); }
        catch (const fs::filesystem_error& e) { std::printf("fixture error=%d\n", e.code().value()); }
        fs::remove_all(root, error);
    }
    OleUninitialize();
    if (!passed) { std::puts("Shell folder drag check failed"); return 1; }
    std::puts("shell_folder_drop=pass same_volume_copy=pass unicode_file=pass nested_folder=pass shortcut_bytes=pass source_preserved=pass cancel=pass");
    return 0;
}
