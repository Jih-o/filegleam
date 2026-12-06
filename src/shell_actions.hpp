#pragma once

#include <windows.h>
#include <objidl.h>

#include <string>

namespace palette {

struct ShellIcon;

bool OpenPath(HWND owner, const std::wstring& path);
bool RevealPath(const std::wstring& path);
bool CopyText(HWND owner, const std::wstring& text);
HRESULT CreateFileCopyData(const std::wstring& path, IDataObject** result);
HRESULT DragFileCopy(HWND source, const std::wstring& path, const ShellIcon* icon);

} // namespace palette
