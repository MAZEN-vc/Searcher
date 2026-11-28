#pragma once

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>

namespace searcher {

std::wstring escapePowerShellSingleQuoted(std::wstring_view s);
bool openExternalUrl(const std::wstring& url);

bool revealInExplorer(const std::wstring& path, bool isDir);
bool revealParentInExplorer(const std::wstring& path);
bool openItem(const std::wstring& path);
bool copyTextToClipboard(HWND hwnd, const std::wstring& text);
bool copyFileToClipboard(HWND hwnd, const std::wstring& path);
bool openTerminalAt(const std::wstring& path, bool isDir);
bool showPropertiesDialog(HWND hwnd, const std::wstring& path);
bool deleteToRecycleBin(HWND hwnd, const std::wstring& path);
std::optional<std::wstring> pickFolderDialog(HWND hwnd, const std::wstring& title = L"Select Folder");

}  // namespace searcher
